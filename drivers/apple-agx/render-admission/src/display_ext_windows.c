/* SPDX-License-Identifier: MIT */
/*
 * Registration, begin and end, interrupts.
 *
 * Without a table of display pipes in the firmware nothing here is ever called
 * again after DriverEntry.  With a table and the switch off, or with one that
 * cannot be used, only StartDevice is taken, because the panel's code refuses
 * resource rows it does not know.
 */
#include "display_ext.h"

#include <aux_klib.h>

#define DEX_MAX_STARTS 4u /* more adapters than one never start at a time */

static struct {
  DCP_TABLE Table;
  PDRIVER_OBJECT Driver;
  DEX_ADAPTER *volatile Adapter[DEX_MAX_STARTS];
  volatile LONG Dead; /* one bit per pipe: off until the next boot */
  volatile LONG Silent; /* no registry: the system may be shutting down */
  DXGKCB_NOTIFY_INTERRUPT NotifyInterrupt;
  UNICODE_STRING Service;
  WCHAR ServiceBuffer[256];
  DRIVER_INITIALIZATION_DATA Panel; /* the callbacks that were taken */
  /* The panel's code keeps the pointer to its list, so a list stays until the
   * same adapter, or the fourth one after it, starts again. */
  volatile LONG Turn;
  struct {
    volatile LONG Used;
    HANDLE Device;
    ADMISSION_CONTEXT *Context;
    DXGKCB_GET_DEVICE_INFORMATION Original;
    DEX_RESOURCES Found;
    DECLSPEC_ALIGN(8) UCHAR List[2048];
  } Start[DEX_MAX_STARTS];
  union {
    ULONGLONG Alignment;
    UCHAR Bytes[sizeof(DCP_TABLE_HEADER) +
                DCP_TABLE_MAX_PIPES * sizeof(DCP_TABLE_PIPE) +
                DCP_TABLE_MAX_RANGES * sizeof(DCP_TABLE_RANGE)];
  } TableData;
} G;

const DCP_TABLE *const DexTable = &G.Table;
const DRIVER_INITIALIZATION_DATA *const DexPanel = &G.Panel;

PDRIVER_OBJECT DexDriverObject(VOID) {
  return G.Driver;
}

VOID DexRecord(PCWSTR Name, ULONG Value) {
  if (ReadAcquire(&G.Silent) == 0)
    AdmissionRecordService(&G.Service, Name, Value);
}

/* One for each target; target 0 is the panel. */
static const PCWSTR DexUnitReceipts[DCP_TABLE_MAX_PIPES] = {
    L"Wom1DisplayExtPipe1", L"Wom1DisplayExtPipe2", L"Wom1DisplayExtPipe3",
    L"Wom1DisplayExtPipe4", L"Wom1DisplayExtPipe5", L"Wom1DisplayExtPipe6",
    L"Wom1DisplayExtPipe7",
};

VOID DexRecordUnit(const DEX_UNIT *Unit) {
  if (ReadAcquire(&G.Silent) == 0)
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, G.ServiceBuffer,
                                DexUnitReceipts[Unit->Target - 1u], REG_BINARY,
                                (PVOID)&Unit->Receipt, sizeof(Unit->Receipt));
}

/* Whoever reads them after a start must not take old ones for new. */
static const PCWSTR DexReceipts[] = {
    L"Wom1DisplayExtCommitMs", L"Wom1DisplayExtCommitStatus",
    L"Wom1DisplayExtDead",     L"Wom1DisplayExtExpired",
    L"Wom1DisplayExtHidden",   L"Wom1DisplayExtPipes",
    L"Wom1DisplayExtPort",     L"Wom1DisplayExtPortKept",
    L"Wom1DisplayExtStart",    L"Wom1DisplayExtTable",
    L"Wom1DisplayExtUnload",
};

/* Also between a stop and the next start, when it has no units. */
static DEX_ADAPTER *AdapterOf(const VOID *context) {
  ULONG i;

  for (i = 0u; i < DEX_MAX_STARTS; ++i) {
    DEX_ADAPTER *a = ReadPointerAcquire((PVOID volatile *)&G.Adapter[i]);

    if (a != NULL && a->Panel == context)
      return a;
  }
  return NULL;
}

DEX_ADAPTER *DexFind(const VOID *MiniportDeviceContext) {
  DEX_ADAPTER *a = AdapterOf(MiniportDeviceContext);

  return a != NULL && a->Units != 0u ? a : NULL;
}

/* ---- resources ------------------------------------------------------------- */

/*
 * The firmware puts the rows of the pipes behind the panel's own ones
 * (ExtPipes.asl.inc, XADD).  Each part has its memory first and then its
 * interrupts, so the first memory row behind an interrupt ends the panel's
 * part.  All behind it is hidden, also what no table explains: the panel must
 * start whatever the firmware says of the pipes.
 * The order is the firmware's: raw and translated resources are "in the same
 * order" (Microsoft, Raw and Translated Resources).
 */

_Use_decl_annotations_ BOOLEAN DexFilterResources(
    const DCP_TABLE *Table, const CM_RESOURCE_LIST *List,
    PCM_RESOURCE_LIST Copy, ULONG Bytes, DEX_RESOURCES *Found) {
  const ULONG pipes = Table->Header != NULL ? Table->Header->PipeCount : 0u;
  const CM_PARTIAL_RESOURCE_LIST *in;
  CM_PARTIAL_RESOURCE_LIST *out;
  ULONG i, room, owner = pipes;
  uint32_t block = DcpBlockCount;
  BOOLEAN lines = FALSE, behind = FALSE;

  RtlZeroMemory(Found, sizeof(*Found));
  if (List == NULL || List->Count != 1u ||
      Bytes < (ULONG)FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList
                                                        .PartialDescriptors))
    return FALSE;
  in = &List->List[0].PartialResourceList;
  out = &Copy->List[0].PartialResourceList;
  room = (Bytes - FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList
                                                     .PartialDescriptors)) /
         sizeof(in->PartialDescriptors[0]);
  Copy->Count = 1u;
  Copy->List[0].InterfaceType = List->List[0].InterfaceType;
  Copy->List[0].BusNumber = List->List[0].BusNumber;
  out->Version = in->Version;
  out->Revision = in->Revision;
  out->Count = 0u;
  for (i = 0u; i < in->Count; ++i) {
    const CM_PARTIAL_RESOURCE_DESCRIPTOR *row = &in->PartialDescriptors[i];

    if (row->Type == CmResourceTypeDeviceSpecific)
      return FALSE; /* data of unknown length follows */
    if (row->Type == CmResourceTypeMemory) {
      behind = behind || lines;
      owner = pipes;
      if (pipes != 0u)
        owner = DcpTableFind(Table, (ULONGLONG)row->u.Memory.Start.QuadPart,
                             &block);
      if (owner != pipes) {
        const DCP_TABLE_AREA *area = &Table->Pipes[owner].Block[block];

        ++Found->Hidden;
        if ((ULONGLONG)row->u.Memory.Start.QuadPart != area->Base ||
            row->u.Memory.Length != area->Size ||
            (Found->Pipe[owner].Blocks >> block & 1u) != 0u)
          Found->Pipe[owner].Wrong = TRUE;
        Found->Pipe[owner].Blocks |= 1u << block;
        continue;
      }
    } else if (row->Type == CmResourceTypeInterrupt && owner != pipes) {
      /* Windows shows a driver its own vector, not the number of the line, so
       * the place in the list says whose it is (dcp_table.h). */
      ++Found->Hidden;
      ++Found->Pipe[owner].Lines;
      if (block != DcpBlockCpu ||
          row->Flags != CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE)
        Found->Pipe[owner].Wrong = TRUE;
      continue;
    }
    lines = lines || row->Type == CmResourceTypeInterrupt;
    if (behind && (row->Type == CmResourceTypeMemory ||
                   row->Type == CmResourceTypeInterrupt)) {
      ++Found->Hidden;
      continue;
    }
    if (out->Count == room)
      return FALSE;
    out->PartialDescriptors[out->Count++] = *row;
  }
  return Found->Hidden != 0u;
}

_Use_decl_annotations_ BOOLEAN DexPipeComplete(const DCP_TABLE *Table,
                                               const DEX_RESOURCES *Found,
                                               ULONG Index) {
  return !Found->Pipe[Index].Wrong &&
         Found->Pipe[Index].Blocks == (1u << DcpBlockCount) - 1u &&
         Found->Pipe[Index].Lines == Table->Pipes[Index].LineCount;
}

static NTSTATUS APIENTRY DexGetDeviceInformation(HANDLE Device,
                                                 PDXGK_DEVICE_INFO Information) {
  ULONG i;

  for (i = 0u; i < DEX_MAX_STARTS; ++i) {
    PCM_RESOURCE_LIST list = (PCM_RESOURCE_LIST)(PVOID)G.Start[i].List;
    NTSTATUS status;

    if (G.Start[i].Used == 0 || G.Start[i].Device != Device)
      continue;
    status = G.Start[i].Original(Device, Information);
    if (NT_SUCCESS(status) &&
        DexFilterResources(&G.Table, Information->TranslatedResourceList, list,
                           sizeof(G.Start[i].List), &G.Start[i].Found))
      Information->TranslatedResourceList = list;
    return status;
  }
  return STATUS_INVALID_PARAMETER; /* only called inside DexStartPanel */
}

/* ---- start ----------------------------------------------------------------- */

/* The panel starts as always, but does not see the rows of the pipes. */
static NTSTATUS DexStartPanel(ADMISSION_CONTEXT *Context,
                              PDXGK_START_INFO StartInfo,
                              PDXGKRNL_INTERFACE Interface, PULONG Sources,
                              PULONG Children, DEX_RESOURCES *Found) {
  DXGKRNL_INTERFACE changed;
  NTSTATUS status;
  ULONG i, tries;

  RtlZeroMemory(Found, sizeof(*Found));
  if (Context == NULL || Interface == NULL ||
      Interface->DxgkCbGetDeviceInformation == NULL)
    return G.Panel.DxgkDdiStartDevice(Context, StartInfo, Interface, Sources,
                                      Children);
  for (i = 0u; i < DEX_MAX_STARTS && G.Start[i].Context != Context; ++i)
    ;
  if (i == DEX_MAX_STARTS)
    i = (ULONG)InterlockedIncrement(&G.Turn) % DEX_MAX_STARTS;
  for (tries = 0u; tries < DEX_MAX_STARTS; ++tries) {
    if (InterlockedCompareExchange(&G.Start[i].Used, 1, 0) == 0)
      break;
    i = (i + 1u) % DEX_MAX_STARTS;
  }
  if (tries == DEX_MAX_STARTS)
    return G.Panel.DxgkDdiStartDevice(Context, StartInfo, Interface, Sources,
                                      Children);
  RtlZeroMemory(&G.Start[i].Found, sizeof(G.Start[i].Found));
  G.Start[i].Device = Interface->DeviceHandle;
  G.Start[i].Original = Interface->DxgkCbGetDeviceInformation;
  G.Start[i].Context = Context;

  changed = *Interface;
  changed.DxgkCbGetDeviceInformation = DexGetDeviceInformation;
  status = G.Panel.DxgkDdiStartDevice(Context, StartInfo, &changed, Sources,
                                      Children);
  /* From here on its copy of the interface is what Windows gave. */
  if (Context->Interface.DxgkCbGetDeviceInformation == DexGetDeviceInformation)
    Context->Interface.DxgkCbGetDeviceInformation = G.Start[i].Original;
  *Found = G.Start[i].Found;
  InterlockedExchange(&G.Start[i].Used, 0);
  return status;
}

static NTSTATUS APIENTRY DexStartDeviceHidden(PVOID MiniportDeviceContext,
                                              PDXGK_START_INFO StartInfo,
                                              PDXGKRNL_INTERFACE Interface,
                                              PULONG Sources, PULONG Children) {
  DEX_RESOURCES found;
  NTSTATUS status = DexStartPanel((ADMISSION_CONTEXT *)MiniportDeviceContext,
                                  StartInfo, Interface, Sources, Children,
                                  &found);

  DexRecord(L"Wom1DisplayExtHidden", found.Hidden);
  return status;
}

/* ---- the pipes of an adapter ----------------------------------------------- */

static VOID APIENTRY DexNotifyInterrupt(
    IN_CONST_HANDLE Device, IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Data) {
  ULONG i;

  for (i = 0u; i < DEX_MAX_STARTS; ++i) {
    DEX_ADAPTER *a = ReadPointerAcquire((PVOID volatile *)&G.Adapter[i]);

    if (a == NULL || a->Device != Device)
      continue;
    InterlockedIncrement(&a->InInterrupt); /* FreePipes waits for it */
    if (ReadULongAcquire(&a->Units) != 0u) {
      DexPanelNotify(a, Data);
      InterlockedDecrement(&a->InInterrupt);
      return;
    }
    InterlockedDecrement(&a->InInterrupt);
  }
  G.NotifyInterrupt(Device, Data);
}

/* The panel's code has stopped using the pipes: no callback is running. */
static VOID EndPipes(DEX_ADAPTER *a) {
  const ULONG units = a->Units;
  ULONG i;

  if (units == 0u)
    return;
  DexFlipsVsync(a, FALSE);
  /* The pipes first: they give their ports back when nothing is sent. */
  for (i = 0u; i < units; ++i)
    if (!DexUnitStop(a->Unit[i])) {
      const ULONG pipe = (ULONG)(a->Unit[i]->Row - G.Table.Pipes);

      InterlockedOr(&G.Dead, 1L << pipe);
      DexRecord(L"Wom1DisplayExtDead", (ULONG)G.Dead);
    }
  DexPortsStop(a);
}

/* Nothing of them runs any more, except perhaps the interrupt routine and the
 * panel's vertical sync. */
static VOID FreePipes(DEX_ADAPTER *a) {
  const ULONG units = a->Units;
  ULONG i;

  WriteULongRelease(&a->Units, 0u);
  KeMemoryBarrier(); /* one that comes later finds none */
  while (ReadAcquire(&a->InInterrupt) != 0)
    YieldProcessor();
  for (i = 0u; i < units; ++i)
    DexUnitFree(a->Unit[i]);
}

static DEX_ADAPTER *AdapterFor(ADMISSION_CONTEXT *panel) {
  DEX_ADAPTER *a;
  ULONG i;

  for (i = 0u; i < DEX_MAX_STARTS; ++i)
    if (G.Adapter[i] != NULL && G.Adapter[i]->Panel == panel)
      return G.Adapter[i];
  a = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), DEX_TAG);
  if (a == NULL)
    return NULL;
  a->Panel = panel;
  KeInitializeSpinLock(&a->PortLock);
  InitializeListHead(&a->Ports);
  ExInitializeFastMutex(&a->PortMutex);
  ExInitializeRundownProtection(&a->PortCallbacks);
  ExRundownCompleted(&a->PortCallbacks); /* DexPortsStart opens it */
  for (i = 0u; i < DEX_MAX_STARTS; ++i)
    if (InterlockedCompareExchangePointer((PVOID volatile *)&G.Adapter[i], a,
                                          NULL) == NULL)
      return a;
  ExFreePoolWithTag(a, DEX_TAG);
  return NULL;
}

/* The memory that pictures lie in, for the CPU, for Windows and for a device. */
static NTSTATUS FindSegment(DEX_ADAPTER *a) {
  ADMISSION_SCANOUT_MEMORY_VIEW view;
  uint64_t physical;
  NTSTATUS status = AdmissionMemoryRuntimeScanoutView(a->Panel, &view);

  if (!NT_SUCCESS(status))
    return status;
  /* Two sources must agree before a device may read there. */
  if (DcpTableTranslate(&G.Table, view.GuestIpaAddress, view.Bytes,
                        &physical) != view.Bytes ||
      physical != view.HostPhysicalAddress)
    return STATUS_DEVICE_CONFIGURATION_ERROR;
  a->SegmentBase = a->Panel->Memory.Topology.Local.Base;
  a->SegmentPhysical = physical;
  a->SegmentBytes = view.Bytes;
  return STATUS_SUCCESS;
}

static BOOLEAN Touches(ULONGLONG a, ULONGLONG aSize, ULONGLONG b,
                       ULONGLONG bSize) {
  return a < b + bSize && b < a + aSize;
}

static BOOLEAN TouchesPipe(const DCP_TABLE_PIPE *row, ULONGLONG base,
                           ULONGLONG size) {
  ULONG i;

  if (Touches(base, size, row->TableStart, row->TableEnd - row->TableStart))
    return TRUE;
  for (i = 0u; i < row->SegmentCount; ++i)
    if (Touches(base, size, row->Segments[i].Physical, row->Segments[i].Size))
      return TRUE;
  for (i = 0u; i < row->RegisterCount; ++i)
    if (Touches(base, size, row->Registers[i].Base, row->Registers[i].Size))
      return TRUE;
  for (i = 0u; i < DcpBlockCount; ++i)
    if (Touches(base, size, row->Block[i].Base, row->Block[i].Size))
      return TRUE;
  return FALSE;
}

/*
 * Stage 2 does not limit what a device reads and writes, so the pages that this
 * driver leaves or puts into the pipe's DARTs are the only border.  Whatever the
 * firmware's table gives to the pipe must therefore be memory that Windows does
 * not use; the table itself knows only the part that lies elsewhere for a
 * device.
 */
static BOOLEAN ApartFromWindows(const DCP_TABLE_PIPE *row) {
  PPHYSICAL_MEMORY_RANGE ranges = MmGetPhysicalMemoryRangesEx2(NULL, 0u);
  BOOLEAN apart = ranges != NULL;
  ULONG i;

  for (i = 0u; apart && (ranges[i].BaseAddress.QuadPart != 0 ||
                         ranges[i].NumberOfBytes.QuadPart != 0);
       ++i) {
    ULONGLONG base = (ULONGLONG)ranges[i].BaseAddress.QuadPart;
    ULONGLONG left = (ULONGLONG)ranges[i].NumberOfBytes.QuadPart;

    while (apart && left != 0u) {
      uint64_t physical;
      const uint64_t piece = DcpTableTranslate(&G.Table, base, left, &physical);

      apart = piece != 0u && !TouchesPipe(row, physical, piece);
      base += piece;
      left -= piece;
    }
  }
  if (ranges != NULL)
    ExFreePool(ranges);
  return apart;
}

static NTSTATUS BeginPipes(ADMISSION_CONTEXT *panel,
                           const DXGKRNL_INTERFACE *windows,
                           const DEX_RESOURCES *found, ULONG *units) {
  DEX_ADAPTER *a = AdapterFor(panel);
  NTSTATUS status;
  ULONG i, count = 0u;

  *units = 0u;
  if (a == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  a->Device = windows->DeviceHandle;
  a->Windows = *windows;
  status = FindSegment(a);
  if (!NT_SUCCESS(status))
    return status;
  DexVidPnStart(a);
  for (i = 0u; i < G.Table.Header->PipeCount; ++i) {
    if (!DexPipeComplete(&G.Table, found, i) || (G.Dead >> i & 1) != 0)
      continue;
    if (!ApartFromWindows(&G.Table.Pipes[i])) {
      status = STATUS_CONFLICTING_ADDRESSES;
      continue;
    }
    a->Unit[count] = DexUnitCreate(a, &G.Table.Pipes[i], count + 1u);
    if (a->Unit[count] != NULL)
      ++count;
    else
      status = STATUS_INSUFFICIENT_RESOURCES;
  }
  if (count == 0u)
    return NT_SUCCESS(status) ? STATUS_DEVICE_CONFIGURATION_ERROR : status;
  G.NotifyInterrupt = windows->DxgkCbNotifyInterrupt;
  DexVidPnInterface(windows->DxgkCbQueryVidPnInterface);
  WriteULongRelease(&a->Units, count);
  panel->Interface.DxgkCbNotifyInterrupt = DexNotifyInterrupt;
  panel->Interface.DxgkCbQueryVidPnInterface = DexQueryVidPnInterface;
  for (i = 0u; i < count; ++i)
    if (!NT_SUCCESS(DexUnitStart(a->Unit[i])))
      status = STATUS_INSUFFICIENT_RESOURCES; /* it stays without a monitor */
  if (NT_SUCCESS(status))
    status = DexPortsStart(a);
  *units = count;
  return status;
}

/* The panel must start, whatever becomes of the pipes. */
static NTSTATUS APIENTRY DexStartDevice(PVOID MiniportDeviceContext,
                                        PDXGK_START_INFO StartInfo,
                                        PDXGKRNL_INTERFACE Interface,
                                        PULONG Sources, PULONG Children) {
  ADMISSION_CONTEXT *panel = MiniportDeviceContext;
  DEX_ADAPTER *a = AdapterOf(panel);
  DEX_RESOURCES found;
  NTSTATUS status, pipes;
  ULONG units;

  InterlockedExchange(&G.Silent, 0);
  if (a != NULL) { /* of an earlier start, as a rule ended by its stop */
    EndPipes(a);
    FreePipes(a);
  }
  status = DexStartPanel(panel, StartInfo, Interface, Sources, Children, &found);
  DexRecord(L"Wom1DisplayExtHidden", found.Hidden);
  if (!NT_SUCCESS(status) || found.Hidden == 0u)
    return status;
  pipes = BeginPipes(panel, Interface, &found, &units);
  DexRecord(L"Wom1DisplayExtStart", (ULONG)pipes);
  DexRecord(L"Wom1DisplayExtPipes", units);
  *Sources += units;
  *Children += units;
  return status;
}

static NTSTATUS APIENTRY DexStopDevice(PVOID Context) {
  DEX_ADAPTER *a = DexFind(Context);

  if (a != NULL)
    EndPipes(a); /* the pictures lie in memory that the panel's code ends */
  return DexPanel->DxgkDdiStopDevice(Context);
}

static NTSTATUS APIENTRY DexStopDeviceAndReleasePostDisplayOwnership(
    PVOID Context, D3DDDI_VIDEO_PRESENT_TARGET_ID Target,
    PDXGK_DISPLAY_INFORMATION Information) {
  DEX_ADAPTER *a = DexFind(Context);

  if (a != NULL)
    EndPipes(a);
  return DexPanel->DxgkDdiStopDeviceAndReleasePostDisplayOwnership(
      Context, Target, Information);
}

/* The panel's code ends its vertical sync only here, and that one runs through
 * DexNotifyInterrupt: what it reads is freed when the panel's code has returned. */
static NTSTATUS APIENTRY DexRemoveDevice(PVOID Context) {
  DEX_ADAPTER *a = NULL;
  NTSTATUS status;
  ULONG i;

  for (i = 0u; i < DEX_MAX_STARTS; ++i)
    if (G.Adapter[i] != NULL && G.Adapter[i]->Panel == Context) {
      a = G.Adapter[i];
      break;
    }
  if (a != NULL)
    EndPipes(a);
  status = DexPanel->DxgkDdiRemoveDevice(Context);
  if (a != NULL) {
    FreePipes(a);
    InterlockedExchangePointer((PVOID volatile *)&G.Adapter[i], NULL);
    ExFreePoolWithTag(a, DEX_TAG);
  }
  return status;
}

/*
 * Windows may unload the image without a removal, or without the stop before it
 * (EXP3181, AdmissionRemoveQuiesce).  Then this ends what would run on into
 * freed code, without the device and without Windows' display code; what a
 * coprocessor may still read stays allocated.  The value says how many pipes
 * needed it; without one nothing is written.
 */
static VOID APIENTRY DexUnload(VOID) {
  ULONG i, n, running = 0u;

  for (i = 0u; i < DEX_MAX_STARTS; ++i) {
    DEX_ADAPTER *a = G.Adapter[i];

    if (a == NULL)
      continue;
    InterlockedExchange(&a->Gone, 1);
    for (n = 0u; n < a->Units; ++n)
      if (a->Unit[n]->Thread != NULL || a->Unit[n]->Tick != NULL)
        ++running;
    EndPipes(a);
  }
  if (running != 0u)
    AdmissionRecordService(&G.Service, L"Wom1DisplayExtUnload", running);
  DexPanel->DxgkDdiUnload();
}

/*
 * Before the adapter loses its power, also at a shutdown: nothing may go on
 * reading memory that the next system owns.  Whatever holds a worker cannot hold
 * the machine: after a time it goes on without it.  Flips still complete, and
 * the units and their ports stay for the way back.
 */
static VOID PowerPipes(DEX_ADAPTER *a, BOOLEAN on) {
  const LONGLONG until = (LONGLONG)KeQueryInterruptTime() + DEX_COMMIT_LIMIT;
  ULONG i;

  if (!on) {
    InterlockedExchange(&G.Silent, 1); /* the registry is closed by then */
    for (i = 0u; i < a->Units; ++i)
      (VOID)DexUnitEnd(a->Unit[i], 1); /* all at once */
  }
  for (i = 0u; i < a->Units; ++i)
    if ((!on || a->Unit[i]->Stop != 0) && DexUnitEnd(a->Unit[i], until) && on)
      (VOID)DexUnitStart(a->Unit[i]); /* else it stays without a monitor */
  if (on)
    InterlockedExchange(&G.Silent, 0);
}

/*
 * A child is a monitor.  Off, it is dark and its source goes on completing
 * flips.  "The driver must handle such situations without failing"
 * (DxgkDdiSetPowerState) is about one that has been pulled: so no failure here.
 * What else brings the picture back: DexCommitVidPn.
 */
static NTSTATUS APIENTRY DexSetPowerState(PVOID Context, ULONG DeviceUid,
                                          DEVICE_POWER_STATE State,
                                          POWER_ACTION Action) {
  DEX_ADAPTER *a = DexFind(Context);
  const BOOLEAN adapter = a != NULL && DeviceUid == DISPLAY_ADAPTER_HW_ID;
  NTSTATUS status;

  if (a != NULL && DeviceUid != 0u && DexUnitOf(a, DeviceUid) != NULL) {
    (VOID)DexUnitSleep(DexUnitOf(a, DeviceUid), State != PowerDeviceD0);
    return STATUS_SUCCESS;
  }
  if (adapter && State != PowerDeviceD0)
    PowerPipes(a, FALSE);
  status = DexPanel->DxgkDdiSetPowerState(Context, DeviceUid, State, Action);
  if (adapter && State == PowerDeviceD0)
    PowerPipes(a, TRUE);
  return status;
}

static BOOLEAN APIENTRY DexInterruptRoutine(PVOID Context, ULONG Message) {
  DEX_ADAPTER *a = AdapterOf(Context);
  BOOLEAN handled = FALSE;
  ULONG i, units;

  if (a != NULL) {
    InterlockedIncrement(&a->InInterrupt);
    units = ReadULongAcquire(&a->Units);
    /* Which line it is Windows does not say, so all are asked. */
    for (i = 0u; i < units; ++i)
      handled = DexUnitInterrupt(a->Unit[i]) || handled;
    InterlockedDecrement(&a->InInterrupt);
  }
  /* The panel's code knows two messages and treats them alike. */
  if (a != NULL && Message > 1u)
    Message = 0u;
  return DexPanel->DxgkDdiInterruptRoutine(Context, Message) || handled;
}

/* ---- registration ---------------------------------------------------------- */

static BOOLEAN DexSwitch(PUNICODE_STRING RegistryPath) {
  DECLARE_CONST_UNICODE_STRING(parameters, L"Parameters");
  DECLARE_CONST_UNICODE_STRING(name, L"ExtDisplay");
  OBJECT_ATTRIBUTES attributes;
  HANDLE service = NULL, key = NULL;
  ULONG bytes = 0u;
  BOOLEAN on = FALSE;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;

  InitializeObjectAttributes(&attributes, RegistryPath,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL,
                             NULL);
  if (!NT_SUCCESS(ZwOpenKey(&service, KEY_READ, &attributes)))
    return FALSE;
  InitializeObjectAttributes(&attributes, (PUNICODE_STRING)&parameters,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, service,
                             NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_QUERY_VALUE, &attributes))) {
    if (NT_SUCCESS(ZwQueryValueKey(key, (PUNICODE_STRING)&name,
                                   KeyValuePartialInformation, value,
                                   sizeof(data.Buffer), &bytes)) &&
        value->Type == REG_DWORD && value->DataLength == sizeof(ULONG) &&
        *(const ULONG *)value->Data == 1u)
      on = TRUE;
    ZwClose(key);
  }
  ZwClose(service);
  return on;
}

/* DcpTableOk with Header NULL: the firmware has no such table.  If it cannot be
 * asked, there may be rows of pipes. */
static DCP_TABLE_STATUS DexReadTable(VOID) {
  ULONG size = 0u, got = 0u;

  if (!NT_SUCCESS(AuxKlibInitialize()))
    return DcpTableShape;
  (void)AuxKlibGetSystemFirmwareTable('ACPI', DCP_TABLE_SIGNATURE, NULL, 0u,
                                      &size);
  if (size == 0u)
    return DcpTableOk;
  if (size > sizeof(G.TableData.Bytes) ||
      !NT_SUCCESS(AuxKlibGetSystemFirmwareTable('ACPI', DCP_TABLE_SIGNATURE,
                                                G.TableData.Bytes, size, &got)))
    return DcpTableShape;
  return DcpTableOpen(&G.Table, G.TableData.Bytes, size);
}

_Use_decl_annotations_ VOID AdmissionDisplayExtRegister(
    PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath,
    DRIVER_INITIALIZATION_DATA *Initialization) {
  const BOOLEAN named = RegistryPath->Length < sizeof(G.ServiceBuffer);
  DCP_TABLE_STATUS status;
  ULONG i;

  /* A path that does not fit: no receipts and no switch. */
  InterlockedExchange(&G.Silent, !named);
  if (named) {
    RtlCopyMemory(G.ServiceBuffer, RegistryPath->Buffer, RegistryPath->Length);
    G.ServiceBuffer[RegistryPath->Length / sizeof(WCHAR)] = 0;
    G.Service.Buffer = G.ServiceBuffer;
    G.Service.Length = RegistryPath->Length;
    G.Service.MaximumLength = (USHORT)sizeof(G.ServiceBuffer);
  }
  status = DexReadTable();
  /* Without a table everything is as without this file.  Also the receipts stay:
   * after a start that hung, the next one comes with the old firmware, and there
   * they are read. */
  if (status == DcpTableOk && G.Table.Header == NULL)
    return;
  if (named) {
    for (i = 0u; i < RTL_NUMBER_OF(DexReceipts); ++i)
      (VOID)RtlDeleteRegistryValue(RTL_REGISTRY_ABSOLUTE, G.ServiceBuffer,
                                   DexReceipts[i]);
    for (i = 0u; i < RTL_NUMBER_OF(DexUnitReceipts); ++i)
      (VOID)RtlDeleteRegistryValue(RTL_REGISTRY_ABSOLUTE, G.ServiceBuffer,
                                   DexUnitReceipts[i]);
  }
  if (status != DcpTableOk)
    DexRecord(L"Wom1DisplayExtTable", (ULONG)status);
  G.Panel = *Initialization;
  if (status != DcpTableOk || !named || !DexSwitch(RegistryPath)) {
    Initialization->DxgkDdiStartDevice = DexStartDeviceHidden;
    return;
  }
  G.Driver = DriverObject;
  Initialization->DxgkDdiStartDevice = DexStartDevice;
  Initialization->DxgkDdiStopDevice = DexStopDevice;
  Initialization->DxgkDdiStopDeviceAndReleasePostDisplayOwnership =
      DexStopDeviceAndReleasePostDisplayOwnership;
  Initialization->DxgkDdiRemoveDevice = DexRemoveDevice;
  Initialization->DxgkDdiUnload = DexUnload;
  Initialization->DxgkDdiSetPowerState = DexSetPowerState;
  Initialization->DxgkDdiInterruptRoutine = DexInterruptRoutine;
  DexVidPnRegister(Initialization);
}
