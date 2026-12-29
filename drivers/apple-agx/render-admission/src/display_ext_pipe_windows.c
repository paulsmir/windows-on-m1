/* SPDX-License-Identifier: MIT */
/*
 * One display pipe in Windows: registers, memory, the worker that owns the
 * pipe at PASSIVE level, the DPC that sends pictures, the interrupt.
 * What happens when is decided in display_ext_pipe.c.
 */
#include "display_ext.h"

#include <acpiioct.h>

#ifndef DISPLAY_ADAPTER_HW_ID
#define DISPLAY_ADAPTER_HW_ID 0xFFFFFFFF /* video.h: the adapter itself */
#endif

#define RESET_METHOD 'TSRD' /* DRST(pipe): 1 = the reset pulse was seen */

#define OWNED 1
#define AGAIN 2

typedef struct DEX_BLOCK {
  LIST_ENTRY Link;
  PVOID Base;
  PUCHAR Cpu;
} DEX_BLOCK;

/* ---- registers ----------------------------------------------------------- */

/* Without the device all bits are one, as for one that was pulled out. */
static uint32_t Read32(void *context, DCP_BLOCK_KIND block, uint32_t offset) {
  const DEX_UNIT *unit = context;

  if (DexGone(unit->Adapter))
    return ~0u;
  return READ_REGISTER_ULONG((volatile ULONG *)(unit->Block[block] + offset));
}
static void Write32(void *context, DCP_BLOCK_KIND block, uint32_t offset,
                    uint32_t value) {
  const DEX_UNIT *unit = context;

  if (DexGone(unit->Adapter))
    return;
  __dsb(_ARM64_BARRIER_SY); /* page tables and messages are in memory */
  WRITE_REGISTER_ULONG((volatile ULONG *)(unit->Block[block] + offset), value);
}
static uint64_t Read64(void *context, DCP_BLOCK_KIND block, uint32_t offset) {
  const DEX_UNIT *unit = context;

  if (DexGone(unit->Adapter))
    return ~0ull;
  return READ_REGISTER_ULONG64(
      (volatile ULONG64 *)(unit->Block[block] + offset));
}
static void Write64(void *context, DCP_BLOCK_KIND block, uint32_t offset,
                    uint64_t value) {
  const DEX_UNIT *unit = context;

  if (DexGone(unit->Adapter))
    return;
  __dsb(_ARM64_BARRIER_SY);
  WRITE_REGISTER_ULONG64((volatile ULONG64 *)(unit->Block[block] + offset),
                         value);
}
static void Delay(void *context, uint32_t microseconds) {
  UNREFERENCED_PARAMETER(context);
  while (microseconds != 0u) { /* 50 is the most a driver may take at once */
    const uint32_t part = microseconds < 50u ? microseconds : 50u;

    KeStallExecutionProcessor(part);
    microseconds -= part;
  }
}

/* ---- the operating system for the backend ---------------------------------- */

static uint64_t OsNow(void *context) {
  ULONG64 counter;

  UNREFERENCED_PARAMETER(context);
  return KeQueryInterruptTimePrecise(&counter) / 10u;
}

static uint64_t OsWallClock(void *context) {
  LARGE_INTEGER time;

  UNREFERENCED_PARAMETER(context);
  KeQuerySystemTimePrecise(&time);
  return (uint64_t)(time.QuadPart / 10000 - 11644473600000ll); /* from 1601 */
}

static bool OsAllocate(void *context, size_t size, DCP_MEMORY *memory) {
  DEX_UNIT *unit = context;
  PHYSICAL_ADDRESS lowest, highest, boundary;
  ULONGLONG guest;
  DEX_BLOCK *block;
  size_t skip;

  if (size == 0u || size > MAXULONG)
    return false;
  lowest.QuadPart = boundary.QuadPart = 0;
  highest.QuadPart = MAXLONGLONG;
  block = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*block), DEX_TAG);
  if (block == NULL)
    return false;
  size += DCP_DEVICE_PAGE;
  /* Write-combined: not cached, and ordinary memory for the compiler. */
  block->Base = MmAllocateContiguousNodeMemory(
      size, lowest, highest, boundary, PAGE_READWRITE | PAGE_WRITECOMBINE,
      MM_ANY_NODE_OK);
  if (block->Base == NULL) {
    ExFreePoolWithTag(block, DEX_TAG);
    return false;
  }
  guest = (ULONGLONG)MmGetPhysicalAddress(block->Base).QuadPart;
  skip = (size_t)(0u - guest) & (DCP_DEVICE_PAGE - 1u);
  size -= DCP_DEVICE_PAGE;
  /* What the coprocessor is told must be memory of Windows. */
  if (DcpTableTranslate(DexTable, guest + skip, size, &memory->Physical) !=
      size) {
    MmFreeContiguousMemory(block->Base);
    ExFreePoolWithTag(block, DEX_TAG);
    return false;
  }
  block->Cpu = (PUCHAR)block->Base + skip;
  RtlZeroMemory(block->Cpu, size);
  memory->Cpu = block->Cpu;
  memory->Size = size;
  InsertHeadList(&unit->Memory, &block->Link);
  return true;
}

static void OsFree(void *context, const DCP_MEMORY *memory) {
  DEX_UNIT *unit = context;
  PLIST_ENTRY e;

  if (DexGone(unit->Adapter))
    return; /* nobody can tell any more whether it is read */
  for (e = unit->Memory.Flink; e != &unit->Memory; e = e->Flink) {
    DEX_BLOCK *block = CONTAINING_RECORD(e, DEX_BLOCK, Link);

    if (block->Cpu == memory->Cpu) {
      RemoveEntryList(&block->Link);
      MmFreeContiguousMemory(block->Base);
      ExFreePoolWithTag(block, DEX_TAG);
      return;
    }
  }
}

static uint8_t *OsReserved(void *context, uint64_t physical, uint64_t size) {
  const DEX_UNIT *unit = context;
  ULONG i;

  for (i = 0u; i < DEX_MAX_VIEWS; ++i)
    if (unit->View[i].Cpu != NULL && physical >= unit->View[i].Physical &&
        size <= unit->View[i].Size &&
        physical - unit->View[i].Physical <= unit->View[i].Size - size)
      return unit->View[i].Cpu + (physical - unit->View[i].Physical);
  return NULL;
}

static DCP_STATUS OsLink(void *context, const AXD_PHY_OP *op, uint32_t id) {
  UNREFERENCED_PARAMETER(id); /* the port answers at once */
  return DexPortLink(context, (ULONG)op->Kind, op->Value, op->Value2)
             ? DcpOk
             : DcpInvalid;
}

/* One that begins later sees what the core has said before: listening or not. */
static void OsWaitInterrupt(void *context) {
  KeMemoryBarrier(); /* what it says is visible before the count is read */
  while (ReadAcquire(&((DEX_UNIT *)context)->InInterrupt) != 0)
    YieldProcessor();
}

/*
 * The line is level-triggered: a message that nobody reads would call the
 * interrupt routine for ever, also on this processor.  So that one empties the
 * mailbox whenever the core does not listen, except during the pulse, when a
 * register access could hang.  The coprocessor is halted for that at a level
 * that no interrupt passes.
 */
static bool OsPulseReset(void *context) {
  DEX_UNIT *unit = context;
  const DXGKRNL_INTERFACE *windows = &unit->Adapter->Windows;
  ACPI_EVAL_INPUT_BUFFER_COMPLEX in;
  ACPI_EVAL_OUTPUT_BUFFER out;
  NTSTATUS status;
  KIRQL irql;

  if (DexGone(unit->Adapter))
    return false;
  RtlZeroMemory(&in, sizeof(in));
  RtlZeroMemory(&out, sizeof(out));
  in.Signature = ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE;
  in.MethodNameAsUlong = RESET_METHOD;
  in.Size = sizeof(in);
  in.ArgumentCount = 1u;
  in.Argument[0].Type = ACPI_METHOD_ARGUMENT_INTEGER;
  in.Argument[0].DataLength = sizeof(ULONG);
  in.Argument[0].Argument = unit->Row->Pipe;
  KeRaiseIrql(HIGH_LEVEL, &irql);
  InterlockedExchange(&unit->Quiet, 1);
  while (ReadAcquire(&unit->InInterrupt) != 0)
    YieldProcessor();
  DcpBackendSilence(&unit->Backend);
  KeLowerIrql(irql);
  status = windows->DxgkCbEvalAcpiMethod(unit->Adapter->Device,
                                         DISPLAY_ADAPTER_HW_ID, &in, sizeof(in),
                                         &out, sizeof(out));
  InterlockedExchange(&unit->Quiet, 0);
  if (NT_SUCCESS(status) &&
      (out.Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE || out.Count != 1u ||
       out.Argument[0].Type != ACPI_METHOD_ARGUMENT_INTEGER))
    status = STATUS_ACPI_INVALID_DATA;
  unit->ResetAnswer =
      NT_SUCCESS(status) ? out.Argument[0].Argument : (ULONG)status;
  return unit->ResetAnswer == 1u;
}

static const DCP_OS_OPS OsOps = {
    .Now = OsNow,
    .WallClock = OsWallClock,
    .Allocate = OsAllocate,
    .Free = OsFree,
    .Reserved = OsReserved,
    .Link = OsLink,
    .WaitInterrupt = OsWaitInterrupt,
    .PulseReset = OsPulseReset,
};

/* ---- the monitor's modes ------------------------------------------------------ */

static VOID LockModes(DEX_UNIT *unit) {
  KeEnterCriticalRegion();
  ExAcquireFastMutexUnsafe(&unit->ModesMutex); /* PASSIVE stays */
}
const DEX_MODES *DexModesBegin(DEX_UNIT *Unit) {
  LockModes(Unit);
  return &Unit->Modes;
}
VOID DexModesEnd(DEX_UNIT *Unit) {
  ExReleaseFastMutexUnsafe(&Unit->ModesMutex);
  KeLeaveCriticalRegion();
}

static VOID Indicate(DEX_UNIT *unit, BOOLEAN connected) {
  DXGK_CHILD_STATUS status;

  /* Before that Windows does not know the child, and it will ask. */
  if (InterlockedCompareExchange(&unit->Asked, 0, 0) == 0 ||
      DexGone(unit->Adapter))
    return;
  RtlZeroMemory(&status, sizeof(status));
  status.Type = StatusConnection;
  status.ChildUid = unit->Target;
  status.HotPlug.Connected = connected;
  (VOID)unit->Adapter->Windows.DxgkCbIndicateChildStatus(unit->Adapter->Device,
                                                         &status);
}

static void OpMonitor(void *context, bool present) {
  DEX_UNIT *unit = context;
  const DCP_CORE *core = &unit->Core;
  DEX_MODES *modes = &unit->Modes;
  const BOOLEAN before = unit->Connected != 0;
  BOOLEAN same = FALSE;
  PUCHAR edid = NULL;
  ULONG size = 0u;

  if (present && core->EdidSize != 0u) {
    /* Without memory the monitor works, but has no name. */
    edid = ExAllocatePool2(POOL_FLAG_NON_PAGED, core->EdidSize, DEX_TAG);
    if (edid != NULL) {
      size = (ULONG)core->EdidSize;
      RtlCopyMemory(edid, core->Edid, size);
    }
  }
  LockModes(unit);
  if (present && before)
    same = modes->Count == core->TimingCount && modes->EdidSize == size &&
           RtlEqualMemory(modes->Timings, core->Timings,
                          core->TimingCount * sizeof(core->Timings[0])) &&
           (size == 0u || RtlEqualMemory(modes->Edid, edid, size));
  if (modes->Edid != NULL)
    ExFreePoolWithTag(modes->Edid, DEX_TAG);
  modes->Edid = edid;
  modes->EdidSize = size;
  modes->Count = present ? core->TimingCount : 0u;
  RtlZeroMemory(&modes->List, sizeof(modes->List));
  if (present) {
    RtlCopyMemory(modes->Timings, core->Timings,
                  core->TimingCount * sizeof(core->Timings[0]));
    DcpBuildModeList(modes->Timings, modes->Count, &core->Row->Modes,
                     modes->Index, &modes->List);
  }
  DexModesEnd(unit);
  InterlockedExchange(&unit->Connected, present);
  if (present && !before) /* a new monitor begins with its power on */
    (VOID)DexUnitSleep(unit, FALSE);
  if (same || (!before && !present))
    return;
  if (before)
    Indicate(unit, FALSE); /* only a new monitor is asked for its modes */
  if (present)
    Indicate(unit, TRUE);
}

/* ---- the operating system for the pipe ------------------------------------------- */

static bool OpAcquire(void *context, uint32_t epoch) {
  return DexPortAcquire(context, epoch) != FALSE;
}
static void OpRelease(void *context, uint32_t epoch) {
  DexPortRelease(context, epoch);
}
static bool OpMapRange(void *context) {
  DEX_UNIT *unit = context;

  return DcpBackendMapRange(&unit->Backend, unit->Adapter->SegmentPhysical,
                            unit->Adapter->SegmentBytes) == DcpOk;
}
static bool OpHide(void *context) {
  return DcpBackendHideRange(&((DEX_UNIT *)context)->Backend) == DcpOk;
}
static bool OpShow(void *context, uint64_t *address) {
  DEX_UNIT *unit = context;

  *address = unit->Backend.Range.Address;
  return DcpBackendShowRange(&unit->Backend) == DcpOk;
}
static void OpCommitted(void *context, uint32_t id, bool done) {
  DEX_UNIT *unit = context;
  BOOLEAN restored = FALSE;
  KIRQL irql;

  KeAcquireSpinLock(&unit->Lock, &irql);
  if (id == unit->CommitId) {
    unit->DoneId = id;
    unit->Done = done;
    KeSetEvent(&unit->Committed, IO_NO_INCREMENT, FALSE);
    restored = id == unit->RestoreId;
  }
  KeReleaseSpinLock(&unit->Lock, irql);
  if (restored) /* every commit has closed the pipe, so nothing old is seen */
    DexFlipsResume(unit);
}
static void OpReleased(void *context, DEX_RELEASE reason) {
  if (reason == DexReleaseExpired)
    DexRecord(L"Wom1DisplayExtExpired", ((DEX_UNIT *)context)->Target);
  DexFlipsReleased(context, reason);
}
static void OpOpened(void *context) {
  DexFlipsOpened(context);
}
static bool OpTake(void *context, DEX_PICTURE *picture) {
  return DexFlipsTake(context, picture) != FALSE;
}
static void OpShown(void *context, uint64_t sequence) {
  DexFlipsShown(context, sequence);
}
static void OpSilence(void *context) {
  DcpBackendSilence(&((DEX_UNIT *)context)->Backend);
}

static const DEX_PIPE_OPS PipeOps = {
    .Now = OsNow,
    .Acquire = OpAcquire,
    .Release = OpRelease,
    .MapRange = OpMapRange,
    .Hide = OpHide,
    .Show = OpShow,
    .Monitor = OpMonitor,
    .Committed = OpCommitted,
    .Released = OpReleased,
    .Opened = OpOpened,
    .Take = OpTake,
    .Shown = OpShown,
    .Silence = OpSilence,
};

/* ---- who runs the pipe ------------------------------------------------------------- */

static BOOLEAN TryOwn(DEX_UNIT *unit) {
  LONG old;

  do {
    old = ReadAcquire(&unit->Owner);
  } while (InterlockedCompareExchange(&unit->Owner,
                                      old == 0 ? OWNED : old | AGAIN, old) !=
           old);
  return old == 0;
}

/* next: from DexPipeRun.  Armed inside, so that the newest result wins. */
static VOID Disown(DEX_UNIT *unit, uint64_t next) {
  const uint64_t now = OsNow(unit);
  LARGE_INTEGER due;

  if (unit->Ended == 0) {
    if (next == 0u) {
      (VOID)KeCancelTimer(&unit->Timer);
    } else if (next <= now) {
      (VOID)KeInsertQueueDpc(&unit->Dpc, NULL, NULL);
    } else {
      due.QuadPart = -(LONGLONG)((next - now) * 10u);
      (VOID)KeSetTimer(&unit->Timer, due, &unit->TimerDpc);
    }
  }
  if ((InterlockedExchange(&unit->Owner, 0) & AGAIN) != 0 && unit->Ended == 0)
    (VOID)KeInsertQueueDpc(&unit->Dpc, NULL, NULL);
}

static KDEFERRED_ROUTINE UnitDpc;
_Use_decl_annotations_ static VOID UnitDpc(PKDPC Dpc, PVOID Context,
                                           PVOID Argument1, PVOID Argument2) {
  DEX_UNIT *unit = Context;
  BOOLEAN passive;
  uint64_t next;

  UNREFERENCED_PARAMETER(Dpc);
  UNREFERENCED_PARAMETER(Argument1);
  UNREFERENCED_PARAMETER(Argument2);
  if (!TryOwn(unit))
    return; /* the owner queues it again */
  next = DexPipeRun(&unit->Pipe, false);
  passive = unit->Pipe.Passive || unit->Late != 0 ||
            unit->Pipe.Asleep != (unit->Asleep != DEX_AWAKE) ||
            unit->Receipt.NoPlanes != (ULONG)unit->NoPlanes;
  Disown(unit, passive && next <= OsNow(unit) ? 0u : next);
  if (passive)
    DexUnitWake(unit);
}

VOID DexUnitWake(DEX_UNIT *Unit) {
  (VOID)KeSetEvent(&Unit->Wake, IO_NO_INCREMENT, FALSE);
}

BOOLEAN DexUnitInterrupt(DEX_UNIT *Unit) {
  BOOLEAN ours = FALSE;

  /* Two lines need not have one lock.  The core has one reader: the line stays
   * up until that one is through, and the interrupt comes again. */
  if (InterlockedIncrement(&Unit->InInterrupt) != 1) {
    InterlockedDecrement(&Unit->InInterrupt);
    return TRUE;
  }
  if (Unit->Core.Listening || Unit->Pipe.Dead) {
    const uint32_t before = Unit->Core.InHead;

    DexPipeInterrupt(&Unit->Pipe);
    ours = Unit->Core.InHead != before || Unit->Pipe.Flood;
  } else if (ReadAcquire(&Unit->Quiet) == 0 && !Unit->Backend.Confirmed) {
    OpSilence(Unit); /* its reset has not ended yet */
  }
  if (ours && Unit->Ended == 0)
    (VOID)KeInsertQueueDpc(&Unit->Dpc, NULL, NULL);
  InterlockedDecrement(&Unit->InInterrupt);
  return ours;
}

/* ---- the worker ---------------------------------------------------------------------- */

static VOID PortWishes(DEX_UNIT *unit) {
  DEX_PIPE *pipe = &unit->Pipe;
  DEX_PORT_NEWS news;

  DexPortNews(unit, &news);
  if (news.Offer) {
    pipe->Port = news.Port;
    DexPipePort(pipe, news.Epoch, news.Lanes);
  }
  if (news.Low) { /* perhaps another monitor by now */
    DexPipePlug(pipe, news.Epoch, false);
    (VOID)DexPipeRun(pipe, true);
  }
  DexPipePlug(pipe, news.Epoch, news.Plugged != FALSE);
  for (; news.Pulses != 0u; --news.Pulses)
    DexPipePulse(pipe, news.Epoch);
  if (news.Going)
    DexPipeGoing(pipe, news.Epoch, news.Deadline);
}

static VOID WindowsWishes(DEX_UNIT *unit) {
  BOOLEAN commit, visible;
  ULONG id;
  DEX_MODE mode;
  KIRQL irql;

  KeAcquireSpinLock(&unit->Lock, &irql);
  commit = unit->CommitNew;
  id = unit->CommitId;
  mode = unit->Commit;
  visible = unit->Visible;
  unit->CommitNew = FALSE;
  KeReleaseSpinLock(&unit->Lock, irql);
  if (commit)
    DexPipeCommit(&unit->Pipe, id, &mode);
  DexPipeVisible(&unit->Pipe, visible != FALSE);
  DexPipeAsleep(&unit->Pipe, ReadAcquire(&unit->Asleep) != DEX_AWAKE);
  if (InterlockedExchange(&unit->Late, 0) != 0)
    DexPipeLate(&unit->Pipe);
}

/* Whoever reads it after a check without a picture must see where it ended. */
static VOID Tell(DEX_UNIT *unit) {
  const DEX_PIPE *pipe = &unit->Pipe;
  const DEX_PIPE_COUNTS *counts = &pipe->Counts;
  DEX_UNIT_RECEIPT now;

  RtlZeroMemory(&now, sizeof(now));
  now.Version = 1u;
  now.Pipe = unit->Row->Pipe;
  now.Stage = (ULONG)DexPipeStage(pipe);
  now.Highest = now.Stage > unit->Receipt.Highest ? now.Stage
                                                  : unit->Receipt.Highest;
  now.ResetStep = (ULONG)unit->Backend.Step;
  now.ResetAnswer = unit->ResetAnswer;
  now.Dead = pipe->Dead;
  now.Failures = counts->Failures;
  now.LastFailure = counts->LastFailure;
  now.Restarts = counts->Restarts;
  now.Losses = counts->Losses;
  now.Aborted = counts->Aborted;
  now.Floods = counts->Floods;
  now.Pulses = counts->Pulses;
  now.Modes = unit->Modes.List.Count; /* only this thread changes them */
  now.EdidBytes = unit->Modes.EdidSize;
  now.ReadOnly = unit->Backend.Range.ReadOnly;
  now.NoPlanes = (ULONG)ReadAcquire(&unit->NoPlanes);
  if (RtlEqualMemory(&now, &unit->Receipt, sizeof(now)))
    return;
  unit->Receipt = now;
  DexRecordUnit(unit);
}

static VOID Own(DEX_UNIT *unit) {
  LONG old;

  /* Only a DPC can have it, and that one does not wait. */
  while ((old = InterlockedCompareExchange(&unit->Owner, OWNED, 0)) != 0)
    YieldProcessor();
}

static KSTART_ROUTINE UnitWorker;
_Use_decl_annotations_ static VOID UnitWorker(PVOID Context) {
  DEX_UNIT *unit = Context;

  (VOID)KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
  Own(unit);
  DexPipeStart(&unit->Pipe);
  Disown(unit, 0u);
  while (ReadAcquire(&unit->Stop) == 0) {
    uint64_t next;
    bool offered;

    Own(unit);
    PortWishes(unit);
    WindowsWishes(unit);
    offered = unit->Pipe.PortOffered;
    next = DexPipeRun(&unit->Pipe, true);
    Tell(unit);
    if (offered && !unit->Pipe.PortOffered)
      DexUnitWake(unit); /* PortWishes lets another port in */
    Disown(unit, next);
    (VOID)KeWaitForSingleObject(&unit->Wake, Executive, KernelMode, FALSE, NULL);
  }
  Own(unit);
  WindowsWishes(unit); /* whoever waits gets an answer */
  if (!DexGone(unit->Adapter)) {
    (VOID)DexPipeStop(&unit->Pipe);
    Tell(unit);
  }
  InterlockedExchange(&unit->Ended, 1);
  Disown(unit, 0u);
  PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ---- wishes of Windows ------------------------------------------------------------------ */

static ULONG Commit(DEX_UNIT *Unit, const DEX_MODE *Mode, BOOLEAN restore) {
  BOOLEAN idle;
  ULONG id;
  KIRQL irql;

  KeAcquireSpinLock(&Unit->Lock, &irql);
  id = ++Unit->CommitId;
  if (id == 0u)
    id = Unit->CommitId = 1u;
  Unit->RestoreId = restore ? id : 0u;
  Unit->Commit = *Mode;
  Unit->CommitNew = TRUE;
  KeClearEvent(&Unit->Committed);
  idle = Unit->Thread == NULL;
  if (idle) { /* nothing runs: off is true, on is not */
    Unit->CommitNew = FALSE;
    Unit->DoneId = id;
    Unit->Done = !Mode->On;
    KeSetEvent(&Unit->Committed, IO_NO_INCREMENT, FALSE);
  }
  KeReleaseSpinLock(&Unit->Lock, irql);
  if (idle && restore)
    DexFlipsResume(Unit);
  DexUnitWake(Unit);
  return id;
}

ULONG DexUnitCommit(DEX_UNIT *Unit, const DEX_MODE *Mode) {
  return Commit(Unit, Mode, FALSE);
}

VOID DexUnitRestore(DEX_UNIT *Unit, const DEX_MODE *Mode) {
  (VOID)Commit(Unit, Mode, TRUE);
}

NTSTATUS DexUnitWait(DEX_UNIT *Unit, ULONG Id, LONGLONG Until) {
  LARGE_INTEGER left;
  NTSTATUS status;
  KIRQL irql;

  left.QuadPart = (LONGLONG)KeQueryInterruptTime() - Until;
  if (left.QuadPart > 0)
    left.QuadPart = 0;
  (VOID)KeWaitForSingleObject(&Unit->Committed, Executive, KernelMode, FALSE,
                              &left);
  KeAcquireSpinLock(&Unit->Lock, &irql);
  if (Unit->DoneId != Id)
    status = STATUS_IO_TIMEOUT;
  else
    status = Unit->Done ? STATUS_SUCCESS : STATUS_UNSUCCESSFUL;
  KeReleaseSpinLock(&Unit->Lock, irql);
  return status;
}

VOID DexUnitVisible(DEX_UNIT *Unit, BOOLEAN Visible) {
  KIRQL irql;

  KeAcquireSpinLock(&Unit->Lock, &irql);
  Unit->Visible = Visible;
  KeReleaseSpinLock(&Unit->Lock, irql);
  DexUnitWake(Unit);
}

BOOLEAN DexUnitSleep(DEX_UNIT *Unit, BOOLEAN Asleep) {
  const LONG old =
      InterlockedExchange(&Unit->Asleep, Asleep ? DEX_ASLEEP : DEX_AWAKE);

  DexUnitWake(Unit);
  return old != DEX_AWAKE;
}

/* ---- begin and end ------------------------------------------------------------------------- */

static BOOLEAN MapView(DEX_UNIT *unit, ULONG index, ULONGLONG physical,
                       ULONGLONG size) {
  PHYSICAL_ADDRESS base;

  base.QuadPart = (LONGLONG)physical;
  unit->View[index].Cpu =
      MmMapIoSpaceEx(base, (SIZE_T)size, PAGE_READWRITE | PAGE_WRITECOMBINE);
  unit->View[index].Physical = physical;
  unit->View[index].Size = size;
  return unit->View[index].Cpu != NULL;
}

DEX_UNIT *DexUnitCreate(DEX_ADAPTER *Adapter, const DCP_TABLE_PIPE *Row,
                        ULONG Target) {
  DCP_BACKEND_CONFIG config;
  DEX_UNIT *unit;
  ULONG i;

  unit = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*unit), DEX_TAG);
  if (unit == NULL)
    return NULL;
  unit->Adapter = Adapter;
  unit->Row = Row;
  unit->Target = Target;
  unit->Joined = DEX_NO_SOURCE;
  unit->Visible = TRUE;
  unit->Ended = 1;
  InitializeListHead(&unit->Memory);
  KeInitializeSpinLock(&unit->Lock);
  ExInitializeFastMutex(&unit->ModesMutex);
  KeInitializeEvent(&unit->Wake, SynchronizationEvent, FALSE);
  KeInitializeEvent(&unit->Committed, NotificationEvent, FALSE);
  KeInitializeDpc(&unit->Dpc, UnitDpc, unit);
  KeInitializeDpc(&unit->TimerDpc, UnitDpc, unit);
  KeInitializeTimer(&unit->Timer);

  for (i = 0u; i < DcpBlockCount; ++i) {
    PHYSICAL_ADDRESS base;

    base.QuadPart = (LONGLONG)Row->Block[i].Base;
    unit->Block[i] = MmMapIoSpaceEx(base, (SIZE_T)Row->Block[i].Size,
                                    PAGE_READWRITE | PAGE_NOCACHE);
    if (unit->Block[i] == NULL)
      goto Failed;
  }
  if (!MapView(unit, 0u, Row->TableStart, Row->TableEnd - Row->TableStart))
    goto Failed;
  for (i = 0u; i < Row->SegmentCount; ++i)
    if (!MapView(unit, i + 1u, Row->Segments[i].Physical, Row->Segments[i].Size))
      goto Failed;

  unit->Io.Context = unit;
  unit->Io.Read32 = Read32;
  unit->Io.Write32 = Write32;
  unit->Io.Read64 = Read64;
  unit->Io.Write64 = Write64;
  unit->Io.Delay = Delay;
  DcpTableConfig(Row, &config);
  config.Io = &unit->Io;
  config.Os = &OsOps;
  config.OsContext = unit;
  if (DcpBackendInit(&unit->Backend, &config) != DcpOk)
    goto Failed;
  unit->Made = TRUE;
  DcpCoreInit(&unit->Core, config.Row->Pipe, &DcpBackendOps, &unit->Backend);
  DexPipeInit(&unit->Pipe, &PipeOps, unit, &unit->Core, 0u, AXD_DP_LINK_HBR3);
  unit->Tick = ExAllocateTimer(DexFlipsTick, unit, EX_TIMER_HIGH_RESOLUTION);
  if (unit->Tick == NULL)
    goto Failed;
  return unit;

Failed:
  DexUnitFree(unit);
  return NULL;
}

NTSTATUS DexUnitStart(DEX_UNIT *Unit) {
  OBJECT_ATTRIBUTES attributes;
  HANDLE thread;
  NTSTATUS status;

  Unit->Stop = 0;
  Unit->Ended = 0;
  InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
  status = PsCreateSystemThread(&thread, SYNCHRONIZE, &attributes, NULL, NULL,
                                UnitWorker, Unit);
  if (!NT_SUCCESS(status)) {
    Unit->Ended = 1;
    return status;
  }
  status = ObReferenceObjectByHandle(thread, SYNCHRONIZE, *PsThreadType,
                                     KernelMode, (PVOID *)&Unit->Thread, NULL);
  NT_ASSERT(NT_SUCCESS(status)); /* a handle that was just created */
  ZwClose(thread);
  return status;
}

BOOLEAN DexUnitEnd(DEX_UNIT *Unit, LONGLONG Until) {
  LARGE_INTEGER left;

  InterlockedExchange(&Unit->Stop, 1);
  if (Unit->Thread == NULL)
    return TRUE;
  DexUnitWake(Unit);
  left.QuadPart = (LONGLONG)KeQueryInterruptTime() - Until;
  if (left.QuadPart > 0)
    left.QuadPart = 0;
  if (KeWaitForSingleObject(Unit->Thread, Executive, KernelMode, FALSE,
                            Until == 0 ? NULL : &left) != STATUS_SUCCESS)
    return FALSE;
  ObDereferenceObject(Unit->Thread);
  Unit->Thread = NULL;
  return TRUE;
}

BOOLEAN DexUnitStop(DEX_UNIT *Unit) {
  PEX_TIMER tick = Unit->Tick;

  /* Without a limit: a thread that runs on would use a stopped device, or at the
   * unload freed code.  Each wait inside it has a limit of its own. */
  (VOID)DexUnitEnd(Unit, 0);
  OsWaitInterrupt(Unit); /* one that has not seen the end may queue a DPC */
  (VOID)KeCancelTimer(&Unit->Timer);
  /* Its routine may queue the DPC and set it once more; the latter does nothing
   * for a timer that is being deleted, and this waits for the routine. */
  WritePointerRelease((PVOID volatile *)&Unit->Tick, NULL);
  if (tick != NULL)
    (VOID)ExDeleteTimer(tick, TRUE, TRUE, NULL);
  KeFlushQueuedDpcs(); /* its DPCs and timers have ended */
  return !Unit->Pipe.Dead;
}

VOID DexUnitFree(DEX_UNIT *Unit) {
  ULONG i;

  /* What a device may still read is not freed; the list is forgotten. */
  if (Unit->Made)
    (VOID)DcpBackendFree(&Unit->Backend);
  for (i = 0u; i < DEX_MAX_VIEWS; ++i)
    if (Unit->View[i].Cpu != NULL)
      MmUnmapIoSpace(Unit->View[i].Cpu, (SIZE_T)Unit->View[i].Size);
  for (i = 0u; i < DcpBlockCount; ++i)
    if (Unit->Block[i] != NULL)
      MmUnmapIoSpace((PVOID)Unit->Block[i], (SIZE_T)Unit->Row->Block[i].Size);
  if (Unit->Modes.Edid != NULL)
    ExFreePoolWithTag(Unit->Modes.Edid, DEX_TAG);
  ExFreePoolWithTag(Unit, DEX_TAG);
}
