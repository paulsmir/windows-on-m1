/* SPDX-License-Identifier: MIT */
/*
 * Flips on their way to the screens, and what Windows is told about them.
 *
 * Windows may flip at device interrupt level, and the reports must be made
 * there, so the state has a lock that works at any level.  Nothing is called
 * while it is held.  Rules: display_ext_route.h.
 */
#include "display_ext.h"

#define DARK_RATE (60u << 16) /* no monitor: flips still have to complete */

KIRQL DexFlipLock(DEX_ADAPTER *Adapter) {
  KIRQL irql;

  KeRaiseIrql(HIGH_LEVEL, &irql);
  KeAcquireSpinLockAtDpcLevel(&Adapter->FlipLock);
  return irql;
}

VOID DexFlipUnlock(DEX_ADAPTER *Adapter, KIRQL Irql) {
  KeReleaseSpinLockFromDpcLevel(&Adapter->FlipLock);
  KeLowerIrql(Irql);
}

DEX_UNIT *DexUnitOf(const DEX_ADAPTER *Adapter, ULONG Target) {
  return Target - 1u < Adapter->Units ? Adapter->Unit[Target - 1u] : NULL;
}

ULONG DexTargets(const DEX_ADAPTER *Adapter, ULONG Source) {
  ULONG t, targets = 0u;

  for (t = 0u; t <= Adapter->Units; ++t)
    if (Adapter->Path[t].Source == Source)
      targets |= 1u << t;
  return targets;
}

static uint64_t Now(VOID) {
  ULONG64 counter;

  return KeQueryInterruptTimePrecise(&counter);
}

VOID DexFlipsInit(DEX_ADAPTER *Adapter) {
  ULONG i;

  KeInitializeSpinLock(&Adapter->FlipLock);
  Adapter->Shared = Adapter->Due = Adapter->Reports = 0;
  for (i = 0u; i < DEX_MAX_TARGETS; ++i) {
    RtlZeroMemory(&Adapter->Path[i], sizeof(Adapter->Path[i]));
    Adapter->Path[i].Source = DEX_NO_SOURCE;
    Adapter->Told[i] = 0ull;
    Adapter->Source[i].Sequence = 0ull;
    Adapter->Source[i].Visible = TRUE; /* there is nothing to see yet */
    DexGroupInit(&Adapter->Source[i].Group, 0u, 0ull);
  }
}

/* ---- reports ---------------------------------------------------------------- */

typedef struct DEX_REPORT {
  BOOLEAN Wanted;
  DEX_PLANES Planes;
  ULONGLONG Address;
} DEX_REPORT;

static VOID Report(DEX_ADAPTER *a, ULONG target) {
  DEX_REPORT r;
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 planes[DEX_FLIP_PLANES];
  const DEX_FLIP *flip;
  ULONG source, i;
  KIRQL irql;

  RtlZeroMemory(&r, sizeof(r));
  irql = DexFlipLock(a);
  source = a->Path[target].Source;
  if (source != DEX_NO_SOURCE && a->Vsync != 0) {
    r.Wanted = TRUE;
    flip = DexGroupReport(&a->Source[source].Group, target);
    if (flip != NULL) {
      /* Black has no address, and Windows "still expects a non-NULL physical
       * address" (DXGKARGCB_NOTIFY_INTERRUPT_DATA): the last one stays, as in
       * the panel's reports. */
      if (flip->Address != 0ull)
        a->Told[target] = flip->Address;
      r.Planes = flip->Planes;
    }
    if (!DexGroupReused(&a->Source[source].Group, a->Told[target]))
      r.Address = a->Told[target]; /* else none: a sync without news */
  }
  DexFlipUnlock(a, irql);
  if (!r.Wanted)
    return;
  RtlZeroMemory(&data, sizeof(data));
  if (r.Planes.Count != 0u) {
    RtlZeroMemory(planes, sizeof(planes));
    for (i = 0u; i < r.Planes.Count; ++i) {
      planes[i].LayerIndex = r.Planes.Plane[i].Layer;
      planes[i].PresentId = r.Planes.Plane[i].PresentId;
    }
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
    data.CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId = target;
    data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount =
        r.Planes.Count;
    data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = planes;
  } else {
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    data.CrtcVsync.VidPnTargetId = target;
    data.CrtcVsync.PhysicalAddress.QuadPart = (LONGLONG)r.Address;
  }
  a->Windows.DxgkCbNotifyInterrupt(a->Device, &data);
}

/* Device interrupt level.  Two reporters could pass each other and tell of an
 * older picture last, so the first one does the work of all. */
static BOOLEAN APIENTRY ReportAll(PVOID context) {
  DEX_ADAPTER *a = context;

  if (InterlockedIncrement(&a->Reports) != 1)
    return TRUE;
  do {
    const LONG due = InterlockedExchange(&a->Due, 0);
    ULONG t;

    for (t = 0u; t < DEX_MAX_TARGETS; ++t)
      if ((due >> t & 1) != 0)
        Report(a, t);
  } while (InterlockedDecrement(&a->Reports) != 0);
  (VOID)a->Windows.DxgkCbQueueDpc(a->Device);
  return TRUE;
}

static VOID ReportSoon(DEX_ADAPTER *a, ULONG targets) {
  BOOLEAN done;

  if (DexGone(a))
    return;
  InterlockedOr(&a->Due, (LONG)targets);
  if (!NT_SUCCESS(a->Windows.DxgkCbSynchronizeExecution(a->Device, ReportAll, a,
                                                        0u, &done)))
    DbgPrintEx(DPFLTR_IHVVIDEO_ID, DPFLTR_ERROR_LEVEL,
               "AppleAgx: no interrupt for a report\n"); /* the next one tells */
}

static VOID PassOn(DEX_ADAPTER *a, const DXGKARGCB_NOTIFY_INTERRUPT_DATA *data) {
  a->Windows.DxgkCbNotifyInterrupt(a->Device,
                                   (DXGKARGCB_NOTIFY_INTERRUPT_DATA *)data);
}

VOID DexPanelNotify(DEX_ADAPTER *Adapter,
                    const DXGKARGCB_NOTIFY_INTERRUPT_DATA *Data) {
  const BOOLEAN sync = Data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC;
  LONG shared;

  if (!sync &&
      Data->InterruptType != DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2) {
    PassOn(Adapter, Data);
    return;
  }
  shared = ReadAcquire(&Adapter->Shared);
  if (shared != 0) {
    DEX_GROUP *group = &Adapter->Source[shared - 1].Group;
    BOOLEAN ours = sync;
    uint64_t sequence = 0ull;
    KIRQL irql = DexFlipLock(Adapter);

    if (sync) {
      sequence = DexGroupFindAddress(
          group, (uint64_t)Data->CrtcVsync.PhysicalAddress.QuadPart);
    } else {
      const DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *plane =
          Data->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo;
      ULONG n = Data->CrtcVsyncWithMultiPlaneOverlay2
                    .MultiPlaneOverlayVsyncInfoCount;

      for (; n != 0u; --n, ++plane) {
        const uint64_t one =
            DexGroupFindId(group, plane->LayerIndex, plane->PresentId);

        if (one > sequence)
          sequence = one;
      }
      ours = sequence != 0ull; /* else a flip from before the monitor came */
    }
    if (sequence != 0ull)
      (VOID)DexGroupShown(group, 0u, sequence, Now());
    DexFlipUnlock(Adapter, irql);
    if (ours) {
      InterlockedOr(&Adapter->Due, 1);
      (VOID)ReportAll(Adapter);
      return;
    }
  } else if (sync) {
    WriteNoFence64((volatile LONG64 *)&Adapter->Told[0],
                   Data->CrtcVsync.PhysicalAddress.QuadPart);
  }
  PassOn(Adapter, Data);
}

/* ---- vertical sync of the pipes ------------------------------------------------ */

static VOID ArmTick(DEX_UNIT *unit, uint64_t next, uint64_t now) {
  PEX_TIMER tick = ReadPointerAcquire((PVOID volatile *)&unit->Tick);

  if (next != 0ull && tick != NULL)
    (VOID)ExSetTimer(tick, -(LONGLONG)(next > now ? next - now : 1ull), 0,
                     NULL);
}

/* Members that keep the others waiting leave.  FlipLock is held. */
static VOID LeaveLate(DEX_ADAPTER *a, ULONG source, uint64_t now) {
  DEX_GROUP *group = &a->Source[source].Group;
  uint64_t slowest = 0ull;
  ULONG t, late;

  if ((group->Members & (group->Members - 1u)) == 0u)
    return; /* nobody else waits */
  for (t = 1u; t <= a->Units; ++t)
    if ((group->Members >> t & 1u) != 0u &&
        a->Unit[t - 1u]->Clock.Period > slowest)
      slowest = a->Unit[t - 1u]->Clock.Period;
  late = DexGroupLate(group, group->Members & ~1u, now,
                      DEX_LATE_PERIODS * slowest);
  for (t = 1u; t <= a->Units; ++t)
    if ((late >> t & 1u) != 0u) {
      DEX_UNIT *unit = a->Unit[t - 1u];

      DexGroupLeave(group, t); /* what it shows stays held */
      InterlockedExchange(&unit->Late, 1);
      (VOID)KeInsertQueueDpc(&unit->Dpc, NULL, NULL);
    }
}

_Use_decl_annotations_ VOID DexFlipsTick(PEX_TIMER Timer, PVOID Context) {
  DEX_UNIT *unit = Context;
  DEX_ADAPTER *a = unit->Adapter;
  uint64_t now, next = 0ull;
  BOOLEAN tick = FALSE;
  ULONG source;
  KIRQL irql;

  UNREFERENCED_PARAMETER(Timer);
  irql = DexFlipLock(a);
  now = Now();
  source = a->Path[unit->Target].Source;
  if (a->Vsync != 0 && source != DEX_NO_SOURCE) {
    tick = DexClockTick(&unit->Clock, now, unit->Awaited);
    LeaveLate(a, source, now);
    next = DexClockNext(&unit->Clock, unit->Awaited);
  }
  DexFlipUnlock(a, irql);
  if (tick)
    ReportSoon(a, 1u << unit->Target);
  ArmTick(unit, next, now);
}

VOID DexFlipsVsync(DEX_ADAPTER *Adapter, BOOLEAN Enable) {
  ULONG t;

  InterlockedExchange(&Adapter->Vsync, Enable ? 1 : 0);
  for (t = 1u; Enable && t <= Adapter->Units; ++t)
    if (Adapter->Path[t].Source != DEX_NO_SOURCE)
      ArmTick(Adapter->Unit[t - 1u], 1ull, 1ull);
}

/* ---- flips ---------------------------------------------------------------------- */

/* The newest picture of its source goes to the pipe.  FlipLock is held. */
static BOOLEAN Offer(DEX_ADAPTER *a, DEX_UNIT *unit) {
  const DEX_PATH *path = &a->Path[unit->Target];
  const DEX_SOURCE *source;
  DEX_PICTURE *next = &unit->Next;

  source = &a->Source[unit->Joined];
  if (source->Sequence == 0ull ||
      (source->Group.Members >> unit->Target & 1u) == 0u)
    return FALSE; /* no picture of this size yet, or it has been left behind */
  RtlZeroMemory(next, sizeof(*next));
  next->Sequence = source->Sequence;
  next->Black = source->Surface.Address == 0ull;
  next->Offset = next->Black ? 0ull : source->Surface.Address - a->SegmentBase;
  next->Format = source->Surface.Format;
  next->Width = path->Size.Width;
  next->Height = path->Size.Height;
  next->Stride = source->Surface.Stride;
  next->Source.Width = path->Size.Width;
  next->Source.Height = path->Size.Height;
  next->Target = path->Rect;
  unit->HasNext = TRUE;
  unit->Awaited = TRUE;
  return TRUE;
}

/* FlipLock is held. */
static VOID Attach(DEX_ADAPTER *a, DEX_UNIT *unit) {
  const ULONG source = a->Path[unit->Target].Source;

  if (!unit->Open || unit->Held || unit->Joined != DEX_NO_SOURCE ||
      source == DEX_NO_SOURCE)
    return;
  unit->Joined = source;
  DexGroupJoin(&a->Source[source].Group, unit->Target);
  if (Offer(a, unit))
    (VOID)KeInsertQueueDpc(&unit->Dpc, NULL, NULL);
}

/* FlipLock is held. */
static VOID IdleIfAlone(DEX_SOURCE *source) {
  if (source->Group.Members == 0u)
    DexGroupIdle(&source->Group);
}

/* The display reads exactly this memory, so nothing outside may be named. */
static BOOLEAN Showable(const DEX_ADAPTER *a, const DEX_PATH *path,
                        const DEX_SURFACE *surface) {
  const ULONGLONG bytes = (ULONGLONG)surface->Stride * path->Size.Height;

  return (surface->Stride & 63u) == 0u &&
         surface->Stride >= (ULONGLONG)path->Size.Width * 4u &&
         (surface->Address & 63u) == 0u &&
         surface->Address >= a->SegmentBase && bytes <= a->SegmentBytes &&
         surface->Address - a->SegmentBase <= a->SegmentBytes - bytes;
}

NTSTATUS DexFlip(DEX_ADAPTER *Adapter, ULONG Source, const DEX_SURFACE *Surface,
                 const DEX_PLANES *Planes, NTSTATUS (*Panel)(PVOID Context),
                 PVOID Context) {
  static const DEX_SURFACE black = {0ull, 0u, 0u};
  DEX_SOURCE *source = &Adapter->Source[Source];
  DEX_SURFACE same;
  NTSTATUS status = STATUS_SUCCESS;
  uint64_t sequence;
  ULONG t;
  KIRQL irql = DexFlipLock(Adapter);

  if (Surface == NULL) { /* the picture stays, if there is a valid one */
    same = source->Sequence != 0ull ? source->Surface : black;
    Surface = &same;
  }
  for (t = 1u; t <= Adapter->Units; ++t)
    if (Surface->Address != 0ull && Adapter->Path[t].Source == Source &&
        !Showable(Adapter, &Adapter->Path[t], Surface)) {
      DexFlipUnlock(Adapter, irql);
      return STATUS_INVALID_PARAMETER;
    }
  sequence = ++Adapter->Sequence;
  DexGroupFlip(&source->Group, sequence, Surface->Address, Planes);
  DexFlipUnlock(Adapter, irql);

  /* The panel can refuse; a picture that it does not show goes nowhere. */
  if (Panel != NULL)
    status = Panel(Context);

  irql = DexFlipLock(Adapter);
  if (!NT_SUCCESS(status)) {
    DexGroupCancel(&source->Group, sequence);
  } else {
    for (t = 1u; t <= Adapter->Units; ++t) {
      DEX_UNIT *unit = Adapter->Unit[t - 1u];

      if (Surface->Address != 0ull && Adapter->Path[t].Source == Source &&
          InterlockedCompareExchange(&unit->Asleep, DEX_AWAKE,
                                     DEX_ASLEEP_COMMITTED) ==
              DEX_ASLEEP_COMMITTED)
        (VOID)KeInsertQueueDpc(&unit->Dpc, NULL, NULL);
    }
    if (sequence > source->Sequence) {
      source->Sequence = sequence;
      source->Surface = *Surface;
      for (t = 1u; t <= Adapter->Units; ++t)
        if (Adapter->Unit[t - 1u]->Joined == Source &&
            Offer(Adapter, Adapter->Unit[t - 1u]))
          (VOID)KeInsertQueueDpc(&Adapter->Unit[t - 1u]->Dpc, NULL, NULL);
    }
    IdleIfAlone(source);
  }
  DexFlipUnlock(Adapter, irql);
  return status;
}

/* A pipe that Windows did not wait for may go on reading the last picture. */
static BOOLEAN StillRead(const DEX_ADAPTER *a, ULONG source) {
  ULONG t;

  for (t = 1u; t <= a->Units; ++t)
    if (a->Unit[t - 1u]->Joined == source)
      return TRUE;
  return FALSE;
}

VOID DexFlipsRoute(DEX_ADAPTER *Adapter, const DEX_PATH *Paths, ULONG Done) {
  const uint64_t now = Now();
  LONG shared = 0;
  ULONG t, s;
  KIRQL irql = DexFlipLock(Adapter);

  for (t = 0u; t <= Adapter->Units; ++t) {
    const DEX_PATH *old = &Adapter->Path[t];
    const DEX_PATH *new = &Paths[t];

    /* A picture of another size cannot be shown again, and the flips of a
     * source that only the panel shows are not known here: what was the newest
     * once may be free memory by now. */
    if (new->Source != DEX_NO_SOURCE &&
        (old->Source != new->Source || old->Size.Width != new->Size.Width ||
         old->Size.Height != new->Size.Height)) {
      BOOLEAN kept = FALSE;

      for (s = 1u; s <= Adapter->Units; ++s)
        if (Adapter->Path[s].Source == new->Source &&
            Adapter->Path[s].Size.Width == new->Size.Width &&
            Adapter->Path[s].Size.Height == new->Size.Height)
          kept = TRUE;
      if (!kept) {
        DEX_GROUP *group = &Adapter->Source[new->Source].Group;

        Adapter->Source[new->Source].Sequence = 0ull;
        if ((group->Members | group->Lost) == 0u)
          DexGroupInit(group, 0u, 0ull);
      }
    }
  }
  for (t = 0u; t <= Adapter->Units; ++t)
    Adapter->Path[t] = Paths[t];
  if (Paths[0].Source != DEX_NO_SOURCE &&
      ((DexTargets(Adapter, Paths[0].Source) & ~1u) != 0u ||
       StillRead(Adapter, Paths[0].Source)))
    shared = (LONG)Paths[0].Source + 1;
  if (shared != Adapter->Shared) {
    if (Adapter->Shared != 0) {
      DEX_SOURCE *source = &Adapter->Source[Adapter->Shared - 1];

      /* From now on the panel's own reports count again. */
      DexGroupLeave(&source->Group, 0u);
      (VOID)DexGroupRelease(&source->Group, 0u, DexReleaseHidden, FALSE);
      IdleIfAlone(source);
    }
    if (shared != 0) {
      DEX_GROUP *group = &Adapter->Source[shared - 1].Group;

      /* It never gets the pictures that are under way to the monitor, so
       * nobody waits for it before the next one. */
      DexGroupJoin(group, 0u);
      (VOID)DexGroupShown(group, 0u, group->Newest, now);
    }
    WriteRelease(&Adapter->Shared, shared);
  }
  for (t = 1u; t <= Adapter->Units; ++t) {
    DEX_UNIT *unit = Adapter->Unit[t - 1u];

    if (Paths[t].Source == DEX_NO_SOURCE) {
      RtlZeroMemory(&unit->Clock, sizeof(unit->Clock));
    } else {
      const ULONG rate = Paths[t].Mode.On ? Paths[t].Rate : DARK_RATE;

      if (unit->Clock.Period != DEX_TICK_SECOND * 65536ull / rate)
        DexClockStart(&unit->Clock, rate, DEX_TICK_SECOND, now);
    }
    if ((Done >> t & 1u) != 0u)
      unit->Held = FALSE; /* else the next commit does it */
    Attach(Adapter, unit);
  }
  DexFlipUnlock(Adapter, irql);
  DexFlipsVsync(Adapter, Adapter->Vsync != 0);
}

VOID DexFlipsHold(DEX_UNIT *Unit) {
  KIRQL irql = DexFlipLock(Unit->Adapter);

  Unit->Held = TRUE;
  DexFlipUnlock(Unit->Adapter, irql);
}

/* Windows goes on without it.  What it shows stays held until it is released. */
VOID DexFlipsLeave(DEX_UNIT *Unit) {
  DEX_ADAPTER *a = Unit->Adapter;
  KIRQL irql = DexFlipLock(a);

  if (Unit->Joined != DEX_NO_SOURCE) {
    DexGroupLeave(&a->Source[Unit->Joined].Group, Unit->Target);
    InterlockedExchange(&Unit->Late, 1);
  }
  DexFlipUnlock(a, irql);
}

VOID DexFlipsResume(DEX_UNIT *Unit) {
  KIRQL irql = DexFlipLock(Unit->Adapter);

  Unit->Held = FALSE;
  Attach(Unit->Adapter, Unit);
  DexFlipUnlock(Unit->Adapter, irql);
}

VOID DexFlipsScanLine(DEX_ADAPTER *Adapter, DXGKARG_GETSCANLINE *Line) {
  const DEX_PATH *path = &Adapter->Path[Line->VidPnTargetId];
  const DEX_CLOCK *clock = &DexUnitOf(Adapter, Line->VidPnTargetId)->Clock;
  uint64_t passed;
  ULONG line = 0u;
  KIRQL irql = DexFlipLock(Adapter);

  /* A vertical sync is reported when the new picture is on its way: that is
   * the beginning of the first line. */
  if (clock->Period != 0ull) {
    passed = Now();
    passed = passed > clock->Last ? (passed - clock->Last) % clock->Period : 0ull;
    line = (ULONG)(passed * path->TotalLines / clock->Period);
  }
  Line->InVerticalBlank = line >= path->Lines;
  Line->ScanLine = Line->InVerticalBlank ? 0u : line;
  DexFlipUnlock(Adapter, irql);
}

/* ---- from the pipe ----------------------------------------------------------------- */

VOID DexFlipsReleased(DEX_UNIT *Unit, DEX_RELEASE Reason) {
  DEX_ADAPTER *a = Unit->Adapter;
  KIRQL irql = DexFlipLock(a);

  Unit->Open = FALSE;
  Unit->HasNext = FALSE;
  Unit->Awaited = FALSE;
  if (Unit->Joined != DEX_NO_SOURCE) {
    DEX_SOURCE *source = &a->Source[Unit->Joined];

    DexGroupLeave(&source->Group, Unit->Target);
    (VOID)DexGroupRelease(&source->Group, Unit->Target, Reason,
                          Unit->Backend.Range.ReadOnly);
    Unit->Joined = DEX_NO_SOURCE;
    InterlockedExchange(&Unit->Late, 0); /* nobody waits for it any more */
    IdleIfAlone(source);
  }
  DexFlipUnlock(a, irql);
}

VOID DexFlipsOpened(DEX_UNIT *Unit) {
  KIRQL irql = DexFlipLock(Unit->Adapter);

  Unit->Open = TRUE;
  Attach(Unit->Adapter, Unit);
  DexFlipUnlock(Unit->Adapter, irql);
}

BOOLEAN DexFlipsTake(DEX_UNIT *Unit, DEX_PICTURE *Picture) {
  KIRQL irql = DexFlipLock(Unit->Adapter);
  const BOOLEAN has = Unit->HasNext;

  if (has)
    *Picture = Unit->Next;
  Unit->HasNext = FALSE;
  DexFlipUnlock(Unit->Adapter, irql);
  return has;
}

VOID DexFlipsShown(DEX_UNIT *Unit, ULONGLONG Sequence) {
  DEX_ADAPTER *a = Unit->Adapter;
  const uint64_t now = Now();
  KIRQL irql = DexFlipLock(a);

  if (Unit->Joined != DEX_NO_SOURCE) {
    const DEX_SOURCE *source = &a->Source[Unit->Joined];

    (VOID)DexGroupShown(&a->Source[Unit->Joined].Group, Unit->Target, Sequence,
                        now);
    if (Sequence >= source->Sequence)
      Unit->Awaited = FALSE;
  }
  DexClockShown(&Unit->Clock, now);
  DexFlipUnlock(a, irql);
  ReportSoon(a, 1u << Unit->Target);
}
