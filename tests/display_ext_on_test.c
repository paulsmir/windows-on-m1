/* SPDX-License-Identifier: MIT */
/*
 * The external display in the GPU driver with the switch on: the real sources
 * (driver.c, display.c, mpo_windows.c, display_ext_*.c, the core and its
 * backend) with the real Windows headers.  Around them a model of what they
 * talk to: the kernel (wdk_kernel.h), dxgkrnl with its VidPN objects and its
 * flips, the panel's scan-out, the USB-C ports, and for each pipe the
 * coprocessor model behind registers and page tables (display_ext_machine.c).
 *
 * Watched all the time: a picture that Windows may write to again is read by no
 * screen, every object of a VidPN is given back, IRQL and locks.
 */
#include <initguid.h>

#include "display_ext.h"

#include "render_allocation.h"

#include <acpiioct.h>
#include <wdmguid.h>

#include "wdk_kernel.h"
#include "display_ext_machine.h"

DRIVER_INITIALIZE DriverEntry;

#define PIPES 2
#define TARGETS (PIPES + 1)
#define MS 1000ull
#define PANEL_PERIOD 16666ull
#define SEGMENT_BASE 0x10000000ull /* as Windows counts */
#define SEGMENT_GUEST 0x40000000ull
#define SEGMENT_PHYSICAL 0xc00000000ull
#define SEGMENT_SIZE 0x18000000ull /* 384 MiB */
#define DEVICE ((HANDLE)0x4711)

static const MACHINE *const Machine[PIPES] = {&Machine0, &Machine1};
static DRIVER_INITIALIZATION_DATA Ddi;
static ADMISSION_CONTEXT *Panel; /* the adapter */

/* ---- receipts ---------------------------------------------------------------- */

static struct {
  WCHAR Name[40];
  ULONG Value;
} Receipts[32];
static BOOLEAN SameName(const WCHAR *a, const WCHAR *b) {
  while (*a != 0 && *a == *b)
    a++, b++;
  return *a == *b;
}
static BOOLEAN NoRegistry; /* the system shuts down */
VOID AdmissionRecordService(PUNICODE_STRING Path, PCWSTR Name, ULONG Value) {
  ULONG i, n;

  CHECK(K.Irql == 0 && !NoRegistry);
  for (i = 0; Receipts[i].Name[0] != 0; i++)
    if (SameName(Receipts[i].Name, Name))
      break;
  CHECK(i < 31);
  for (n = 0; Name[n] != 0; n++)
    Receipts[i].Name[n] = Name[n];
  Receipts[i].Value = Value;
}
static DEX_UNIT_RECEIPT PipeReceipt[PIPES];
static ULONG PipeReceipts;
NTSTATUS RtlWriteRegistryValue(ULONG Relative, PCWSTR Path, PCWSTR Name,
                               ULONG Type, PVOID Data, ULONG Length) {
  static const WCHAR name[] = L"Wom1DisplayExtPipe";
  const ULONG n = RTL_NUMBER_OF(name) - 1;

  CHECK(Relative == RTL_REGISTRY_ABSOLUTE && K.Irql == 0 && !NoRegistry);
  CHECK(Type == REG_BINARY && Length == sizeof(DEX_UNIT_RECEIPT));
  for (ULONG i = 0; i < n; i++)
    CHECK(Name[i] == name[i]);
  CHECK(Name[n] >= L'1' && Name[n] < L'1' + PIPES && Name[n + 1] == 0);
  PipeReceipt[Name[n] - L'1'] = *(const DEX_UNIT_RECEIPT *)Data;
  PipeReceipts++;
  return STATUS_SUCCESS;
}
/* At DriverEntry: what is left from an earlier start of Windows. */
static BOOLEAN KeepReceipts;
NTSTATUS RtlDeleteRegistryValue(ULONG Relative, PCWSTR Path, PCWSTR Name) {
  CHECK(Relative == RTL_REGISTRY_ABSOLUTE && K.Irql == 0);
  for (ULONG i = 0; Receipts[i].Name[0] != 0; i++)
    if (SameName(Receipts[i].Name, Name)) {
      Receipts[i].Name[0] = L'-'; /* the place stays */
      Receipts[i].Name[1] = 0;
      return STATUS_SUCCESS;
    }
  return STATUS_OBJECT_NAME_NOT_FOUND;
}
static ULONG Receipt(const WCHAR *name) {
  for (ULONG i = 0; Receipts[i].Name[0] != 0; i++)
    if (SameName(Receipts[i].Name, name))
      return Receipts[i].Value;
  return 0xffffffffu;
}

/* ---- firmware table --------------------------------------------------------------- */

static struct {
  DCP_TABLE_HEADER H;
  DCP_TABLE_PIPE P[PIPES];
  DCP_TABLE_RANGE R[2];
} T;
static ULONG Switch;

static VOID MakeTable(VOID) {
  UCHAR sum = 0;

  RtlZeroMemory(&T, sizeof(T));
  T.H.Signature = DCP_TABLE_SIGNATURE;
  T.H.Length = sizeof(T);
  T.H.Version = DCP_TABLE_VERSION;
  T.H.HeaderSize = sizeof(T.H);
  T.H.PipeCount = PIPES;
  T.H.PipeSize = sizeof(T.P[0]);
  T.H.RangeCount = 2;
  T.H.RangeSize = sizeof(T.R[0]);
  for (ULONG n = 0; n < PIPES; n++) {
    DCP_TABLE_PIPE *p = &T.P[n];
    const ULONGLONG base = 0x270000000ull + n * 0x100000000ull;
    const ULONGLONG boot = Machine[n]->BootBase;

    p->Pipe = 1 + n;
    RtlCopyMemory(p->Name, "dcpext,t8103", 12);
    p->LineCount = 2;
    p->SegmentCount = 2;
    p->RegisterCount = 7;
    p->AddressBase = 0xf00000000ull;
    p->TableStart = boot;
    p->TableEnd = boot + 0x20000;
    p->FirmwareFirst = 0x10000000;
    p->FirmwareEnd = 0x20000000;
    p->FrameFirst = 0x4000;
    p->FrameEnd = 0xfc000000;
    p->Block[DcpBlockCpu].Base = base + 0xe400000;
    p->Block[DcpBlockCpu].Size = 0x10000;
    p->Block[DcpBlockFirmwareDart].Base = base + 0xe30c000;
    p->Block[DcpBlockFirmwareDart].Size = 0x4000;
    p->Block[DcpBlockDisplayDart].Base = base + 0xd304000;
    p->Block[DcpBlockDisplayDart].Size = 0x4000;
    p->Segments[0].Physical = boot + 0x2338000;
    p->Segments[0].Size = 0x8000;
    p->Segments[0].Text = 1;
    p->Segments[1].Address = 0x2000000;
    p->Segments[1].Physical = boot + 0x2400000;
    p->Segments[1].Size = 0x8000;
    for (ULONG i = 0; i < 7; i++) {
      p->Registers[i].Base = base + i * 0x1000000ull;
      p->Registers[i].Size = i == 0 ? 0x118000 : 0x4000;
    }
  }
  T.R[0].Guest = SEGMENT_GUEST;
  T.R[0].Physical = SEGMENT_PHYSICAL;
  T.R[0].Size = SEGMENT_SIZE;
  T.R[1].Guest = 0x80000000;
  T.R[1].Physical = 0x850000000ull;
  T.R[1].Size = 0x40000000;
  for (ULONG i = 0; i < sizeof(T); i++)
    sum = (UCHAR)(sum + ((PUCHAR)&T)[i]);
  T.H.Checksum = (UCHAR)-sum;
}

/* What Windows uses, as the guest sees it; the low piece lies elsewhere. */
static PHYSICAL_MEMORY_RANGE WindowsMemory[4];
static BOOLEAN NoMemoryList;
static VOID MakeMemory(VOID) {
  RtlZeroMemory(WindowsMemory, sizeof(WindowsMemory));
  WindowsMemory[0].BaseAddress.QuadPart = 0x80000000;
  WindowsMemory[0].NumberOfBytes.QuadPart = 0x40000000;
  WindowsMemory[1].BaseAddress.QuadPart = 0x900000000;
  WindowsMemory[1].NumberOfBytes.QuadPart = 0x80000000;
  NoMemoryList = FALSE;
}
PPHYSICAL_MEMORY_RANGE MmGetPhysicalMemoryRangesEx2(PVOID Partition,
                                                    ULONG Flags) {
  PVOID list;

  CHECK(K.Irql == 0 && Partition == NULL && Flags == 0);
  if (NoMemoryList)
    return NULL;
  list = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(WindowsMemory), 0);
  if (list != NULL)
    RtlCopyMemory(list, WindowsMemory, sizeof(WindowsMemory));
  return list;
}

NTSTATUS AuxKlibInitialize(VOID) { return STATUS_SUCCESS; }
NTSTATUS AuxKlibGetSystemFirmwareTable(ULONG Provider, ULONG Id, PVOID Buffer,
                                       ULONG Length, PULONG Got) {
  *Got = sizeof(T);
  if (Length < sizeof(T))
    return STATUS_BUFFER_TOO_SMALL;
  RtlCopyMemory(Buffer, &T, sizeof(T));
  return STATUS_SUCCESS;
}
VOID RtlInitUnicodeString(PUNICODE_STRING S, PCWSTR Text) {
  S->Buffer = (PWSTR)Text;
  for (S->Length = 0; Text[S->Length / 2] != 0; S->Length += 2) {
  }
  S->MaximumLength = S->Length + 2;
}
NTSTATUS ZwOpenKey(PHANDLE Key, ACCESS_MASK Access, POBJECT_ATTRIBUTES A) {
  *Key = (HANDLE)1;
  return STATUS_SUCCESS;
}
NTSTATUS ZwQueryValueKey(HANDLE Key, PUNICODE_STRING Name,
                         KEY_VALUE_INFORMATION_CLASS Class, PVOID Data,
                         ULONG Length, PULONG Got) {
  KEY_VALUE_PARTIAL_INFORMATION *value = Data;

  value->Type = REG_DWORD;
  value->DataLength = 4;
  *(ULONG *)value->Data = Switch;
  return STATUS_SUCCESS;
}
NTSTATUS ZwClose(HANDLE Handle) {
  if ((THREAD *)Handle >= Thread && (THREAD *)Handle < Thread + THREADS)
    Unreference(Handle);
  return STATUS_SUCCESS;
}
LONG_PTR ObfDereferenceObject(PVOID Object) {
  if ((THREAD *)Object >= Thread && (THREAD *)Object < Thread + THREADS)
    Unreference(Object);
  else
    K.Files--;
  return 0;
}

/* ---- the panel's side of DriverEntry ------------------------------------------------- */

VOID AdmissionBugcheckDisplayRegister(PUNICODE_STRING Path,
                                      DRIVER_INITIALIZATION_DATA *Data) {}
VOID AdmissionRememberDriverObject(PDRIVER_OBJECT DriverObject) {}
VOID AdmissionRememberServicePath(PUNICODE_STRING Path) {}
NTSTATUS AdmissionNativeStagingInitialize(VOID) { return STATUS_SUCCESS; }
BOOLEAN AdmissionRecordDdiStatus(ULONG Id, NTSTATUS Status, ULONG Operation,
                                 ULONGLONG Allocation, ULONGLONG Object) {
  return FALSE;
}
NTSTATUS DxgkInitialize(PDRIVER_OBJECT DriverObject, PUNICODE_STRING Path,
                        PDRIVER_INITIALIZATION_DATA Data) {
  Ddi = *Data;
  return STATUS_SUCCESS;
}

/* ---- registers and memory of the pipes --------------------------------------------------- */

#define WINDOWS_VIEWS 32
static struct {
  UCHAR *Cpu;
  SIZE_T Size;
  ULONG Pipe, Block;
  BOOLEAN Used, Registers;
} Mapped[WINDOWS_VIEWS];
static LONG Mappings, Contiguous;

PVOID MmMapIoSpaceEx(PHYSICAL_ADDRESS Base, SIZE_T Size, ULONG Protect) {
  const ULONGLONG base = (ULONGLONG)Base.QuadPart;
  ULONG n, b, i;

  CHECK(K.Irql == 0);
  if (++K.Allocations == K.FailAt)
    return NULL;
  for (i = 0; Mapped[i].Used; i++)
    CHECK(i + 1 < WINDOWS_VIEWS);
  for (n = 0; n < PIPES; n++) {
    for (b = 0; b < DcpBlockCount; b++)
      if (T.P[n].Block[b].Base == base) {
        CHECK(Size == T.P[n].Block[b].Size &&
              Protect == (PAGE_READWRITE | PAGE_NOCACHE));
        Mapped[i].Cpu = malloc(Size); /* its content is never used */
        Mapped[i].Registers = TRUE;
        goto Found;
      }
    if (Machine[n]->Reserved(base, Size) != NULL) {
      CHECK(Protect == (PAGE_READWRITE | PAGE_WRITECOMBINE));
      Mapped[i].Cpu = Machine[n]->Reserved(base, Size);
      Mapped[i].Registers = FALSE;
      b = 0;
      goto Found;
    }
  }
  CHECK(FALSE && "maps something that is not its own");
Found:
  Mapped[i].Used = TRUE;
  Mapped[i].Size = Size;
  Mapped[i].Pipe = n;
  Mapped[i].Block = b;
  Mappings++;
  return Mapped[i].Cpu;
}
VOID MmUnmapIoSpace(PVOID Cpu, SIZE_T Size) {
  for (ULONG i = 0; i < WINDOWS_VIEWS; i++)
    if (Mapped[i].Used && Mapped[i].Cpu == Cpu && Mapped[i].Size == Size) {
      Mapped[i].Used = FALSE;
      Mappings--;
      if (Mapped[i].Registers)
        free(Cpu);
      return;
    }
  CHECK(FALSE && "not mapped");
}

/* Register accesses take the driver's lines from the headers' macros to here. */
#define FIND(at)                                                               \
  ULONG i;                                                                     \
  for (i = 0;                                                                  \
       !Mapped[i].Used || !Mapped[i].Registers ||                              \
       (const UCHAR *)Register < Mapped[i].Cpu ||                              \
       (const UCHAR *)Register >= Mapped[i].Cpu + Mapped[i].Size;              \
       i++)                                                                    \
    CHECK(i + 1 < WINDOWS_VIEWS);                                              \
  const ULONG at = (ULONG)((const UCHAR *)Register - Mapped[i].Cpu)

static VOID Attach(VOID);
/* The pipe whose reset pulse is under way, plus 1: a register access of an
 * interrupt routine would hang. */
static ULONG Pulsing;
/* A real second processor in the interrupt routine: 1 = it comes, 2 = it stands
 * at a register, 3 = it goes on, 4 = it has left. */
static volatile LONG Second;
int usleep(unsigned int microseconds);
static VOID StandThere(VOID) {
  if (Second != 1)
    return;
  Second = 2;
  usleep(100000);
  Second = 3;
}
static BOOLEAN Unloading; /* the driver goes: no device and no Windows */
#define NOT_IN_PULSE()                                                         \
  CHECK(!Unloading);                                                           \
  CHECK(K.Irql != DEVICE_LEVEL || Pulsing != Mapped[i].Pipe + 1)
static ULONG RegisterReads[PIPES];
unsigned int NtRead32(const volatile VOID *Register) {
  StandThere();
  FIND(at);
  RegisterReads[Mapped[i].Pipe]++;
  NOT_IN_PULSE();
  Attach();
  Preempt();
  return Machine[Mapped[i].Pipe]->Read32(Mapped[i].Block, at);
}
unsigned __int64 NtRead64(const volatile VOID *Register) {
  FIND(at);
  NOT_IN_PULSE();
  Attach();
  return Machine[Mapped[i].Pipe]->Read64(Mapped[i].Block, at);
}
/* The first pipe is called late while it is already hiding its pictures. */
static BOOLEAN LateHiding;
static PUCHAR Attached[PIPES];
static VOID CallLate(VOID) {
  DEX_UNIT *unit = (DEX_UNIT *)Attached[0];

  if (LateHiding && unit != NULL && !unit->Pipe.Open &&
      unit->Joined != DEX_NO_SOURCE) {
    LateHiding = FALSE;
    InterlockedExchange(&unit->Late, 1);
  }
}
VOID NtWrite32(volatile VOID *Register, unsigned int Value) {
  CallLate();
  FIND(at);
  NOT_IN_PULSE();
  Attach();
  Machine[Mapped[i].Pipe]->Write32(Mapped[i].Block, at, Value);
}
VOID NtWrite64(volatile VOID *Register, unsigned __int64 Value) {
  FIND(at);
  NOT_IN_PULSE();
  Attach();
  Machine[Mapped[i].Pipe]->Write64(Mapped[i].Block, at, Value);
}

static struct {
  UCHAR *Cpu;
  ULONGLONG Guest;
  SIZE_T Size;
} Ram[600];
static ULONGLONG NextHigh, NextLow;
PVOID MmAllocateContiguousNodeMemory(SIZE_T Size, PHYSICAL_ADDRESS Lowest,
                                     PHYSICAL_ADDRESS Highest,
                                     PHYSICAL_ADDRESS Boundary, ULONG Protect,
                                     NODE_REQUIREMENT Node) {
  static ULONG n;
  ULONG i;

  CHECK(K.Irql == 0 && Protect == (PAGE_READWRITE | PAGE_WRITECOMBINE));
  if (++K.Allocations == K.FailAt)
    return NULL;
  for (i = 0; Ram[i].Cpu != NULL; i++)
    CHECK(i + 1 < 600);
  Ram[i].Size = Size;
  Ram[i].Cpu = aligned_alloc(0x4000, (Size + 0x7fff) & ~(SIZE_T)0x3fff);
  RtlFillMemory(Ram[i].Cpu, Size, 0xa5);
  /* Below 4 GiB guest and physical address differ (T.R[1]). */
  if (n++ % 2 != 0) {
    Ram[i].Guest = 0x80000000ull + NextLow + 0x1000;
    NextLow = (NextLow + Size + 0x5000) % 0x30000000;
    NextLow &= ~0xfffull;
  } else {
    Ram[i].Guest = 0x900000000ull + NextHigh + 0x1000 * (n % 4);
    NextHigh = (NextHigh + Size + 0x5000) % 0x40000000;
    NextHigh &= ~0xfffull;
  }
  /* The device sees whole 16 KiB pages only, so the piece it can use. */
  Contiguous++;
  {
    const ULONGLONG physical = Ram[i].Guest < 0x100000000ull
                                   ? Ram[i].Guest + 0x7d0000000ull
                                   : Ram[i].Guest;
    for (ULONG p = 0; p < PIPES; p++)
      Machine[p]->AddRam(Ram[i].Cpu, physical, Size);
  }
  return Ram[i].Cpu;
}
VOID MmFreeContiguousMemory(PVOID Base) {
  for (ULONG i = 0; i < 600; i++)
    if (Ram[i].Cpu == Base && Base != NULL) {
      const ULONGLONG physical = Ram[i].Guest < 0x100000000ull
                                     ? Ram[i].Guest + 0x7d0000000ull
                                     : Ram[i].Guest;
      Attach();
      for (ULONG p = 0; p < PIPES; p++)
        Machine[p]->RemoveRam(physical);
      free(Base);
      Ram[i].Cpu = NULL;
      Contiguous--;
      return;
    }
  CHECK(FALSE && "not allocated");
}
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID Base) {
  PHYSICAL_ADDRESS p;

  p.QuadPart = 0;
  for (ULONG i = 0; i < 600; i++)
    if (Ram[i].Cpu == Base)
      p.QuadPart = (LONGLONG)Ram[i].Guest;
  CHECK(p.QuadPart != 0);
  return p;
}

/* The models check the driver's own tables. */
static PUCHAR Attached[PIPES];
static VOID PoolFreed(PVOID memory, SIZE_T size) {
  for (ULONG p = 0; p < PIPES; p++)
    if (Attached[p] >= (PUCHAR)memory && Attached[p] < (PUCHAR)memory + size) {
      Attached[p] = NULL;
      Machine[p]->Attach(NULL, NULL);
    }
}
static VOID Attach(VOID) {
  const DEX_ADAPTER *a = Panel != NULL ? DexFind(Panel) : NULL;

  if (a == NULL) {
    for (ULONG p = 0; p < PIPES; p++)
      if (Attached[p] != NULL)
        Machine[p]->Leave();
    return;
  }
  for (ULONG i = 0; i < a->Units; i++) {
    DEX_UNIT *u = a->Unit[i];

    Attached[u->Row - DexTable->Pipes] = (PUCHAR)u;
    Machine[u->Row - DexTable->Pipes]->Attach(&u->Backend, &u->Core);
  }
}

/* ---- the USB-C ports ------------------------------------------------------------------------ */

typedef struct PORT {
  FILE_OBJECT File;
  DEVICE_OBJECT Device;
  BOOLEAN Exists, Cable, Plugged;
  ULONG Inside; /* the thread that is in the callback, plus 1 */
  LONG References; /* of the interface */
  APPLE_PORT_CALLBACK Callback;
  PVOID Listener;
  BOOLEAN Telling;
  ULONG Teller; /* the thread */
  PDRIVER_NOTIFICATION_CALLBACK_ROUTINE Leaves;
  PVOID LeavesContext;
  ULONG Epoch, Held; /* epoch it was acquired in, 0 = free */
  ULONG Pipe, Acquired, Refused, Released, Links;
  ULONG Torn; /* the listener left while it held the port */
  BOOLEAN RefuseAcquire, RefuseLink;
  ULONGLONG Deadline;
  ULONGLONG Blocked; /* until then its driver does not come back from Release */
} PORT;
static PORT Port[2];
static BOOLEAN PortsRace; /* the ports' own thread is still there */
static struct {
  BOOLEAN Telling;
  PDRIVER_NOTIFICATION_CALLBACK_ROUTINE Routine;
  PVOID Context;
} Arrivals;
static ULONG Epochs;

static VOID Event(PORT *p, APPLE_PORT_EVENT_KIND kind, ULONG value) {
  APPLE_PORT_EVENT e;

  if (p->Callback == NULL)
    return;
  RtlZeroMemory(&e, sizeof(e));
  e.Kind = kind;
  e.Epoch = p->Epoch;
  e.Value = value;
  e.Port = (ULONG)(p - Port);
  e.Deadline = p->Deadline;
  p->Inside = Self + 1;
  p->Callback(p->Listener, &e);
  p->Inside = 0;
}
static BOOLEAN RefuseListen;
static NTSTATUS PortListen(PVOID Context, APPLE_PORT_CALLBACK Callback,
                           PVOID Listener) {
  PORT *p = Context;

  CHECK(K.Irql == 0 && p->Inside != Self + 1 && p->References != 0);
  if (Callback != NULL && RefuseListen)
    return STATUS_NOT_SUPPORTED;
  p->Callback = Callback;
  p->Listener = Listener;
  if (Callback == NULL && p->Held != 0) {
    p->Held = 0;
    p->Torn++;
  }
  if (Callback != NULL && p->Cable) {
    Event(p, ApplePortEventAvailable, 2);
    if (p->Plugged)
      Event(p, ApplePortEventHpd, 1);
  }
  return STATUS_SUCCESS;
}
static NTSTATUS PortAcquire(PVOID Context, ULONG Epoch, ULONG Pipe) {
  PORT *p = Context;

  Preempt();
  CHECK(!Unloading);
  CHECK(K.Irql == 0 && p->Inside != Self + 1 && p->References != 0 && p->Exists);
  CHECK(Pipe >= 1 && Pipe <= PIPES);
  if (Epoch != p->Epoch || !p->Cable || p->RefuseAcquire) {
    p->Refused++;
    return STATUS_REQUEST_NOT_ACCEPTED;
  }
  CHECK(p->Held == 0);
  for (ULONG i = 0; i < 2; i++)
    CHECK(&Port[i] == p || Port[i].Held == 0 || Port[i].Pipe != Pipe);
  p->Held = Epoch;
  p->Pipe = Pipe;
  p->Acquired++;
  Machine[Pipe - 1]->Port((ULONG)(p - Port));
  return STATUS_SUCCESS;
}
static NTSTATUS PortLink(PVOID Context, ULONG Epoch, ULONG Kind, ULONG Value,
                         ULONG Value2) {
  PORT *p = Context;

  CHECK(!Unloading);
  CHECK(K.Irql == 0 && p->Inside != Self + 1 && p->References != 0);
  if (Epoch != p->Epoch || p->Held != Epoch || p->RefuseLink)
    return STATUS_REQUEST_NOT_ACCEPTED;
  p->Links++;
  return STATUS_SUCCESS;
}
static NTSTATUS PortRelease(PVOID Context, ULONG Epoch) {
  PORT *p = Context;

  CHECK(!Unloading);
  CHECK(K.Irql == 0 && p->Inside != Self + 1 && p->References != 0);
  if (p->Held != Epoch)
    return STATUS_REQUEST_NOT_ACCEPTED;
  CHECK(p->Deadline == 0 || K.Clock <= p->Deadline);
  while (K.Clock < p->Blocked)
    Others();
  p->Held = 0;
  p->Released++;
  return STATUS_SUCCESS;
}
static VOID PortReference(PVOID Context) { ((PORT *)Context)->References++; }
static VOID PortDereference(PVOID Context) { ((PORT *)Context)->References--; }

/* The cable to the monitor. */
static VOID Play(ULONGLONG microseconds);
static VOID Cable(ULONG n, BOOLEAN there) {
  PORT *p = &Port[n];

  if (there == p->Cable)
    return;
  if (there) {
    if (p->Held != 0 && K.Clock < p->Deadline)
      Play(p->Deadline - K.Clock); /* the port waits for the old user */
    p->Cable = TRUE;
    p->Epoch = ++Epochs;
    p->Deadline = 0;
    CHECK(p->Held == 0);
    Event(p, ApplePortEventAvailable, 2);
  } else {
    p->Plugged = FALSE;
    p->Deadline = K.Clock + 200 * MS;
    Event(p, ApplePortEventGoing, 0);
    p->Cable = FALSE; /* also if nobody listens */
  }
}
static VOID Plug(ULONG n, BOOLEAN in) {
  Port[n].Plugged = in;
  Event(&Port[n], ApplePortEventHpd, in);
}
static VOID Pulse(ULONG n) { Event(&Port[n], ApplePortEventHpdPulse, 0); }

static VOID Arrive(PORT *p) {
  DEVICE_INTERFACE_CHANGE_NOTIFICATION n;
  UNICODE_STRING name;
  WCHAR text[1] = {(WCHAR)(L'0' + (p - Port))};

  p->Exists = TRUE;
  if (Arrivals.Routine == NULL)
    return;
  RtlZeroMemory(&n, sizeof(n));
  n.Event = GUID_DEVICE_INTERFACE_ARRIVAL;
  n.InterfaceClassGuid = GUID_APPLE_PORT_INTERFACE;
  name.Buffer = text; /* gone when this returns */
  name.Length = name.MaximumLength = 2;
  n.SymbolicLinkName = &name;
  Arrivals.Telling = TRUE;
  Arrivals.Routine(&n, Arrivals.Context);
  Arrivals.Telling = FALSE;
}
static VOID TellLeaves(PORT *p, PVOID n) {
  if (p->Leaves == NULL) {
    CHECK(PortsRace); /* the adapter has stopped since the last one */
    return;
  }
  p->Telling = TRUE;
  p->Teller = Self;
  CHECK(p->Leaves(n, p->LeavesContext) == STATUS_SUCCESS);
  p->Telling = FALSE;
  /* If the adapter is just stopping, that gives the port back. */
  for (ULONG i = 0; PortsRace && Arrivals.Routine == NULL && p->Leaves != NULL;
       i++) {
    CHECK(i < 100000);
    Others();
  }
}
static VOID Leave(PORT *p, BOOLEAN surprise) {
  TARGET_DEVICE_REMOVAL_NOTIFICATION n;

  if (p->Leaves == NULL) {
    p->Exists = FALSE;
    return;
  }
  RtlZeroMemory(&n, sizeof(n));
  n.FileObject = &p->File;
  if (!surprise) {
    n.Event = GUID_TARGET_DEVICE_QUERY_REMOVE;
    TellLeaves(p, &n);
    CHECK(p->References == 0 && p->Callback == NULL); /* else it must stay */
  }
  p->Exists = FALSE;
  p->Cable = p->Plugged = FALSE;
  p->Held = 0;
  p->Torn = 0; /* here it is right: it is like a pulled cable */
  n.Event = GUID_TARGET_DEVICE_REMOVE_COMPLETE;
  TellLeaves(p, &n);
  CHECK(p->References == 0 && p->Callback == NULL && p->Leaves == NULL);
}

/* Another driver does not agree: the device stays. */
static VOID Calms(PORT *p) { /* called off, though nobody had asked us */
  TARGET_DEVICE_REMOVAL_NOTIFICATION n;

  RtlZeroMemory(&n, sizeof(n));
  n.FileObject = &p->File;
  n.Event = GUID_TARGET_DEVICE_REMOVE_CANCELLED;
  TellLeaves(p, &n);
  p->Torn = 0;
}
static VOID Stay(PORT *p) {
  TARGET_DEVICE_REMOVAL_NOTIFICATION n;

  if (p->Leaves == NULL)
    return;
  RtlZeroMemory(&n, sizeof(n));
  n.FileObject = &p->File;
  n.Event = GUID_TARGET_DEVICE_QUERY_REMOVE;
  TellLeaves(p, &n);
  CHECK(p->References == 0 && p->Callback == NULL);
  p->Torn = 0; /* as in Leave */
  n.Event = GUID_TARGET_DEVICE_REMOVE_CANCELLED;
  TellLeaves(p, &n);
}

NTSTATUS IoRegisterPlugPlayNotification(
    IO_NOTIFICATION_EVENT_CATEGORY Category, ULONG Flags, PVOID Data,
    PDRIVER_OBJECT Driver, PDRIVER_NOTIFICATION_CALLBACK_ROUTINE Routine,
    PVOID Context, PVOID *Entry) {
  CHECK(K.Irql == 0 && Driver == (PDRIVER_OBJECT)0x1234);
  if (++K.Allocations == K.FailAt)
    return STATUS_INSUFFICIENT_RESOURCES;
  if (Category == EventCategoryDeviceInterfaceChange) {
    CHECK(Flags == PNPNOTIFY_DEVICE_INTERFACE_INCLUDE_EXISTING_INTERFACES);
    CHECK(IsEqualGUID((const GUID *)Data, &GUID_APPLE_PORT_INTERFACE));
    CHECK(Arrivals.Routine == NULL);
    Arrivals.Routine = Routine;
    Arrivals.Context = Context;
    *Entry = &Arrivals;
    for (ULONG i = 0; i < 2; i++)
      if (Port[i].Exists)
        Arrive(&Port[i]);
    return STATUS_SUCCESS;
  }
  CHECK(Category == EventCategoryTargetDeviceChange);
  for (ULONG i = 0; i < 2; i++)
    if (Data == &Port[i].File) {
      CHECK(Port[i].Leaves == NULL);
      Port[i].Leaves = Routine;
      Port[i].LeavesContext = Context;
      *Entry = &Port[i];
      return STATUS_SUCCESS;
    }
  CHECK(FALSE);
  return STATUS_UNSUCCESSFUL;
}
NTSTATUS IoUnregisterPlugPlayNotificationEx(PVOID Entry) {
  /* It returns when the routine does not run any more. */
  if (Entry == &Arrivals) {
    Arrivals.Routine = NULL;
    while (Arrivals.Telling)
      Others();
  } else {
    PORT *p = Entry;

    /* It waits for the routine, which may wait for a lock of the caller. */
    CHECK(p->Leaves != NULL && (p->Telling || Arrivals.Routine == NULL));
    while (p->Telling && p->Teller != Self)
      Others();
    ((PORT *)Entry)->Leaves = NULL;
  }
  return STATUS_SUCCESS;
}
NTSTATUS IoGetDeviceObjectPointer(PUNICODE_STRING Name, ACCESS_MASK Access,
                                  PFILE_OBJECT *File, PDEVICE_OBJECT *Device) {
  PORT *p = &Port[Name->Buffer[0] - L'0'];

  CHECK(Name->Length == 2 && (p == &Port[0] || p == &Port[1]));
  if (++K.Allocations == K.FailAt || !p->Exists)
    return STATUS_OBJECT_NAME_NOT_FOUND;
  *File = &p->File;
  *Device = &p->Device;
  K.Files++;
  return STATUS_SUCCESS;
}
typedef struct REQUEST {
  IRP Irp;
  IO_STACK_LOCATION Stack[2];
  PKEVENT Event;
  PIO_STATUS_BLOCK Status;
} REQUEST;
static REQUEST Request;
PIRP IoBuildSynchronousFsdRequest(ULONG Major, PDEVICE_OBJECT Device,
                                  PVOID Buffer, ULONG Length,
                                  PLARGE_INTEGER Offset, PKEVENT Event,
                                  PIO_STATUS_BLOCK Status) {
  if (++K.Allocations == K.FailAt)
    return NULL;
  RtlZeroMemory(&Request, sizeof(Request));
  Request.Irp.Tail.Overlay.CurrentStackLocation = &Request.Stack[1];
  Request.Stack[0].MajorFunction = (UCHAR)Major;
  Request.Event = Event;
  Request.Status = Status;
  return &Request.Irp;
}
NTSTATUS IofCallDriver(PDEVICE_OBJECT Device, PIRP Irp) {
  IO_STACK_LOCATION *s = &Request.Stack[0];
  APPLE_PORT_INTERFACE *t;
  PORT *p = NULL;

  CHECK(Irp == &Request.Irp && Irp->IoStatus.Status == STATUS_NOT_SUPPORTED);
  CHECK(s->MajorFunction == IRP_MJ_PNP &&
        s->MinorFunction == IRP_MN_QUERY_INTERFACE);
  for (ULONG i = 0; i < 2; i++)
    if (Device == &Port[i].Device)
      p = &Port[i];
  CHECK(p != NULL);
  t = (APPLE_PORT_INTERFACE *)s->Parameters.QueryInterface.Interface;
  CHECK(s->Parameters.QueryInterface.Size == sizeof(*t) &&
        s->Parameters.QueryInterface.Version == 1);
  t->Header.Size = sizeof(*t);
  t->Header.Version = 1;
  t->Header.Context = p;
  t->Header.InterfaceReference = PortReference;
  t->Header.InterfaceDereference = PortDereference;
  t->Listen = PortListen;
  t->Acquire = PortAcquire;
  t->Link = PortLink;
  t->Release = PortRelease;
  PortReference(p);
  Request.Status->Status = STATUS_SUCCESS;
  KeSetEvent(Request.Event, 0, FALSE);
  return Random(2) != 0 ? STATUS_PENDING : STATUS_SUCCESS;
}

/* ---- pictures ------------------------------------------------------------------------------------- */

#define BUFFERS 4
typedef struct BUFFER {
  ADMISSION_ALLOCATION_HANDLE Handle;
  ULONGLONG Address; /* in the segment */
  ULONGLONG Sequence; /* flip that uses it, 0 = Windows writes there */
} BUFFER;

typedef struct SOURCE {
  BOOLEAN Said; /* Windows has told whether it is visible */
  BUFFER Buffer[BUFFERS];
  ULONG Width, Height, Format;
  BOOLEAN Ready, Visible;
  ULONGLONG Newest;   /* sequence of the last flip */
  ULONGLONG Complete; /* the newest one that Windows knows to be shown */
  struct {
    ULONGLONG Sequence, Id, Address;
    ULONGLONG Off; /* the identifier of layer 1, which it switches off */
    BOOLEAN HasId;
  } Flip[64];
  ULONGLONG Reported[TARGETS];
  ULONG Completions, Syncs[TARGETS];
  ULONGLONG Waiting, MaxGap; /* the oldest flip that waits, since when */
} SOURCE;
static SOURCE Source[TARGETS];
static ULONG Shows[TARGETS]; /* source per target, DEX_NO_SOURCE = dark */
static ULONGLONG Sequence, PresentIds;
static BOOLEAN Flipping;
static ULONG Holding = DEX_NO_SOURCE; /* its flips wait for a commit */
static BOOLEAN VsyncOn;
static BOOLEAN Interrupts; /* the adapter's interrupt is connected */
static BOOLEAN Legacy; /* flips without planes */

static struct { /* the panel's scan-out */
  BOOLEAN Started, Visible, Committed;
  ULONG Width, Height;
  LONGLONG Now, Next;
  LONGLONG Kept; /* the picture before it was hidden */
  BOOLEAN HasNext, Tagged, NextTagged;
  BOOLEAN NextReported; /* told while it was hidden */
  ULONGLONG Tag, NextTag;
  BOOLEAN Off; /* a plane-off flip that completes at the next sync */
  ULONGLONG OffId;
  ULONGLONG Due;
  BOOLEAN Vsync;
  ULONG Refuse; /* flips that it refuses */
  ULONG FailCommit;
} S;

static struct { /* every access of the panel's code, for comparison */
  ULONG Count;
  ULONGLONG Hash;
  ULONGLONG Entry[4096];
} PanelTrace;
static VOID Note(ULONG what, ULONGLONG a, ULONGLONG b) {
  const ULONGLONG v = (ULONGLONG)what << 56 ^ a * 0x9e3779b97f4a7c15ull ^
                      b * 0xc2b2ae3d27d4eb4full;

  PanelTrace.Entry[PanelTrace.Count % 4096] = v;
  PanelTrace.Count++;
  PanelTrace.Hash = (PanelTrace.Hash ^ v) * 0x100000001b3ull;
}

/* A picture that Windows writes to must be on no screen. */
static VOID CheckOne(ULONGLONG address, const char *screen) {
  for (ULONG s = 0; s < TARGETS; s++)
    for (ULONG b = 0; b < BUFFERS; b++) {
      const BUFFER *p = &Source[s].Buffer[b];

      if (p->Address != 0 && address >= p->Address &&
          address < p->Address + p->Handle.Object.Description.Size) {
        if (p->Sequence == 0)
          printf("source %u buffer %u is read by %s\n", s, b, screen);
        CHECK(p->Sequence != 0);
        return;
      }
    }
  CHECK(FALSE && "reads what is no picture");
}
static BOOLEAN Expired; /* a pipe could not be proved to have stopped */
static VOID CheckReads(VOID) {
  ULONGLONG found[MACHINE_READS];

  if (S.Visible && S.Now != 0)
    CheckOne((ULONGLONG)S.Now, "the panel");
  for (ULONG p = 0; p < PIPES; p++) {
    const ULONG n = Machine[p]->Reads(found);

    for (ULONG i = 0; i < n; i++) {
      CHECK(found[i] >= SEGMENT_PHYSICAL &&
            found[i] < SEGMENT_PHYSICAL + SEGMENT_SIZE);
      if (!Expired)
        CheckOne(found[i] - SEGMENT_PHYSICAL + SEGMENT_BASE, "a monitor");
    }
  }
}

/* ---- the panel's scan-out ---------------------------------------------------------------------------- */

static const DEX_SIZE PanelSizes[] = {
    {2560, 1600}, {1920, 1200}, {1920, 1080}, {1680, 1050}, {1440, 900}, {1280, 800}};
#define PANEL_SIZES (sizeof(PanelSizes) / sizeof(PanelSizes[0]))

BOOLEAN AdmissionScanoutSourceModeAt(ADMISSION_CONTEXT *C, ULONG Index,
                                     ULONG *Width, ULONG *Height,
                                     ULONG *Stride) {
  CHECK(C == Panel);
  if (Index >= PANEL_SIZES)
    return FALSE;
  *Width = PanelSizes[Index].Width;
  *Height = PanelSizes[Index].Height;
  *Stride = *Width * 4;
  return TRUE;
}
BOOLEAN AdmissionScanoutSourceModeSupported(ADMISSION_CONTEXT *C, ULONG Width,
                                            ULONG Height, ULONG Stride) {
  for (ULONG i = 0; i < PANEL_SIZES; i++)
    if (PanelSizes[i].Width == Width && PanelSizes[i].Height == Height)
      return Stride == Width * 4;
  return FALSE;
}
BOOLEAN AdmissionScanoutFormatSupported(ADMISSION_CONTEXT *C, D3DDDIFORMAT F) {
  return F == D3DDDIFMT_A8R8G8B8 || F == D3DDDIFMT_A8B8G8R8;
}
ULONG AdmissionScanoutFormatCode(ADMISSION_CONTEXT *C, D3DDDIFORMAT F) {
  return F == D3DDDIFMT_A8R8G8B8 ? 1 : F == D3DDDIFMT_A8B8G8R8 ? 2 : 0;
}
ULONG AdmissionScanoutScalingSupport(ADMISSION_CONTEXT *C, ULONG Width,
                                     ULONG Height) {
  if (!AdmissionScanoutSourceModeSupported(C, Width, Height, Width * 4))
    return 0;
  return Width == 2560 && Height == 1600
             ? 1u << D3DKMDT_VPPS_IDENTITY
             : 1u << D3DKMDT_VPPS_CENTERED | 1u << D3DKMDT_VPPS_STRETCHED |
                   1u << D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
}
BOOLEAN AdmissionScanoutResolveScaling(
    ADMISSION_CONTEXT *C, ULONG Width, ULONG Height,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING Requested,
    D3DKMDT_VIDPN_PRESENT_PATH_SCALING *Resolved) {
  const ULONG support = AdmissionScanoutScalingSupport(C, Width, Height);

  if (support == 0)
    return FALSE;
  if (Requested == D3DKMDT_VPPS_UNPINNED ||
      Requested == D3DKMDT_VPPS_UNINITIALIZED ||
      Requested == D3DKMDT_VPPS_NOTSPECIFIED) {
    *Resolved = (support & 1u << D3DKMDT_VPPS_IDENTITY) != 0
                    ? D3DKMDT_VPPS_IDENTITY
                    : D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
    return TRUE;
  }
  *Resolved = Requested;
  return Requested < 32 && (support >> Requested & 1u) != 0;
}
NTSTATUS AdmissionScanoutCommit(ADMISSION_CONTEXT *C, ULONG Width, ULONG Height,
                                ULONG Stride, D3DDDIFORMAT Format,
                                D3DKMDT_VIDPN_PRESENT_PATH_SCALING Scaling) {
  CHECK(K.Irql == 0);
  Note(1, (ULONGLONG)Width << 32 | Height, (ULONGLONG)Format << 32 | Scaling);
  if (S.FailCommit != 0) {
    S.FailCommit--;
    return STATUS_DEVICE_HARDWARE_ERROR;
  }
  if (!S.Visible) { /* what waits has the size of the old mode */
    S.HasNext = FALSE;
    S.Kept = 0;
  }
  S.Committed = TRUE;
  S.Width = Width;
  S.Height = Height;
  return STATUS_SUCCESS;
}
NTSTATUS AdmissionScanoutSetVisible(ADMISSION_CONTEXT *C, BOOLEAN Visible) {
  CHECK(K.Irql == 0);
  Note(2, Visible, 0);
  if (S.Visible && !Visible) { /* its black picture; the last one is kept */
    S.Kept = S.HasNext ? 0 : S.Now;
    S.Now = 0;
  } else if (!S.Visible && Visible) {
    if (!S.HasNext)
      S.Now = S.Kept;
    S.Kept = 0;
  }
  S.Visible = Visible;
  return STATUS_SUCCESS;
}
VOID AdmissionScanoutColorTestRefresh(ADMISSION_CONTEXT *C) {}
NTSTATUS AdmissionScanoutQueueDeferred(ADMISSION_CONTEXT *C) {
  Note(3, 0, 0);
  return STATUS_SUCCESS;
}
VOID AdmissionScanoutTagMpoFlip(ADMISSION_CONTEXT *C, ULONGLONG PresentId) {
  S.Tagged = TRUE;
  S.Tag = PresentId;
}
VOID AdmissionScanoutClearMpoFlip(ADMISSION_CONTEXT *C) { S.Tagged = FALSE; }
NTSTATUS AdmissionScanoutMpoPlaneOff(ADMISSION_CONTEXT *C, ULONGLONG Id) {
  Note(4, Id, 0);
  S.Off = TRUE; /* reported at the next sync, also with identifier 0 */
  S.OffId = Id;
  return STATUS_SUCCESS;
}
NTSTATUS AdmissionScanoutQueuePresent(ADMISSION_CONTEXT *C,
                                      const DXGKARG_SETVIDPNSOURCEADDRESS *A) {
  CHECK(A->VidPnSourceId == 0 && A->PrimarySegment == 2);
  CHECK(Shows[0] != DEX_NO_SOURCE ||
        (Shows[1] == DEX_NO_SOURCE && Shows[2] == DEX_NO_SOURCE));
  Note(5, (ULONGLONG)A->PrimaryAddress.QuadPart, A->Flags.Value);
  if (S.Refuse != 0) {
    S.Refuse--;
    return STATUS_DEVICE_BUSY;
  }
  if (S.HasNext && S.Visible)
    return STATUS_DEVICE_BUSY; /* one at a time */
  S.HasNext = TRUE;
  S.NextReported = FALSE;
  S.Kept = 0;
  S.Next = A->PrimaryAddress.QuadPart;
  S.NextTagged = S.Tagged;
  S.NextTag = S.Tag;
  S.Tagged = FALSE;
  return STATUS_SUCCESS;
}
ULONG AdmissionScanoutReceiptState(ADMISSION_CONTEXT *C) { return 0; }
BOOLEAN AdmissionScanoutMpoEffective(ADMISSION_CONTEXT *C) { return FALSE; }
BOOLEAN AdmissionScanoutMpoScaledSource(ADMISSION_CONTEXT *C) { return FALSE; }
BOOLEAN AdmissionScanoutMpoModeMap(ADMISSION_CONTEXT *C,
                                   ADMISSION_MPO_MODE_MAP *Map) {
  return FALSE;
}
BOOLEAN AdmissionScanoutMpoPool(ADMISSION_CONTEXT *C, ULONGLONG *Base,
                                ULONGLONG *Bytes) {
  *Base = SEGMENT_BASE;
  *Bytes = SEGMENT_SIZE;
  return TRUE;
}
NTSTATUS AdmissionScanoutReleasePostDisplay(ADMISSION_CONTEXT *C,
                                            D3DDDI_VIDEO_PRESENT_TARGET_ID Id,
                                            PDXGK_DISPLAY_INFORMATION Info) {
  Note(6, Id, 0);
  S.Started = S.Visible = FALSE;
  return STATUS_SUCCESS;
}

/* The panel's vertical sync at device level. */
static VOID PanelSync(VOID) {
  DXGKARGCB_NOTIFY_INTERRUPT_DATA data;
  DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 plane;
  BOOLEAN tagged = FALSE;
  ULONGLONG id = 0;
  LONGLONG told = 0;
  const KIRQL old = K.Irql;

  S.Due = K.Clock + PANEL_PERIOD;
  if (!S.Started)
    return;
  if (S.HasNext && S.Visible) {
    S.HasNext = FALSE;
    S.Now = S.Next;
    tagged = S.NextTagged && !S.NextReported;
    id = S.NextTag;
  } else if (S.HasNext && !S.NextReported) {
    /* A flip to a hidden source is told at once and kept for later. */
    S.NextReported = TRUE;
    tagged = S.NextTagged;
    id = S.NextTag;
    told = S.Next;
  } else if (S.Off) {
    tagged = TRUE;
    id = S.OffId;
    S.Off = S.HasNext = FALSE;
    S.Now = S.Kept = 0;
  }
  CheckReads();
  if (!S.Vsync)
    return;
  RtlZeroMemory(&data, sizeof(data));
  if (tagged) {
    RtlZeroMemory(&plane, sizeof(plane));
    plane.PresentId = id;
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2;
    data.CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount = 1;
    data.CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo = &plane;
  } else {
    data.InterruptType = DXGK_INTERRUPT_CRTC_VSYNC;
    data.CrtcVsync.PhysicalAddress.QuadPart = told != 0 ? told : S.Now;
  }
  K.Irql = DEVICE_LEVEL;
  Panel->Interface.DxgkCbNotifyInterrupt(DEVICE, &data);
  K.Irql = old;
}

/* ---- the rest of the panel's code ----------------------------------------------------------------------- */

NTSTATUS AdmissionDdiStartDeviceGated(PVOID Context, PDXGK_START_INFO Info,
                                      PDXGKRNL_INTERFACE Interface,
                                      PULONG Sources, PULONG Children) {
  ADMISSION_CONTEXT *c = Context;

  c->Interface = *Interface;
  c->Memory.Topology.Local.Base = SEGMENT_BASE;
  c->Started = TRUE;
  *Sources = *Children = 1;
  RtlZeroMemory(&S, sizeof(S));
  S.Due = K.Clock + PANEL_PERIOD;
  S.Started = TRUE;
  return Interface->DxgkCbGetDeviceInformation(Interface->DeviceHandle,
                                               &c->DeviceInformation);
}
static ULONGLONG ViewPhysical;
NTSTATUS AdmissionMemoryRuntimeScanoutView(ADMISSION_CONTEXT *C,
                                           ADMISSION_SCANOUT_MEMORY_VIEW *View) {
  RtlZeroMemory(View, sizeof(*View));
  View->GuestIpaAddress = SEGMENT_GUEST;
  View->HostPhysicalAddress = ViewPhysical;
  View->Bytes = SEGMENT_SIZE;
  return STATUS_SUCCESS;
}
NTSTATUS AdmissionMemoryRuntimeResolveLocal(ADMISSION_CONTEXT *C,
                                            ULONGLONG Address, ULONGLONG Bytes,
                                            ULONGLONG Offset,
                                            ADMISSION_LOCAL_MEMORY_VIEW *View) {
  return STATUS_INVALID_ADDRESS; /* only a receipt asks */
}
static VOID AnyInterrupt(VOID);
NTSTATUS AdmissionDdiStopDevice(PVOID Context) {
  Note(7, 0, 0);
  /* The memory of the pictures ends here. */
  for (ULONG p = 0; p < PIPES && !Expired; p++) {
    ULONGLONG found[MACHINE_READS];

    CHECK(Machine[p]->Reads(found) == 0);
  }
  /* The interrupt is still connected, and a coprocessor may want something. */
  AnyInterrupt();
  S.Started = S.Visible = FALSE;
  ((ADMISSION_CONTEXT *)Context)->Started = FALSE;
  return STATUS_SUCCESS;
}
static ULONG PanelUnloads;
VOID AdmissionDdiUnload(VOID) {
  /* Whatever this layer had is quiet before the panel's code ends. */
  CHECK(K.Threads == PortsRace && Arrivals.Routine == NULL && K.Files == 0);
  PanelUnloads++;
}
static BOOLEAN AdapterThere;
NTSTATUS AdmissionDdiRemoveDevice(PVOID Context) {
  /* Only here the panel's code ends its vertical sync (AdmissionRemoveQuiesce),
   * and a last one may still be inside this layer. */
  CHECK(!AdapterThere || K.Pool != 0);
  /* The pictures lie in memory that this ends. */
  for (ULONG p = 0; p < PIPES && !Expired; p++) {
    ULONGLONG found[MACHINE_READS];

    CHECK(!Machine[p]->Running() && Machine[p]->Reads(found) == 0);
  }
  S.Started = Interrupts = TRUE;
  PanelSync();
  S.Started = Interrupts = FALSE;
  CHECK(!AdapterThere || K.Pool != 0);
  free(Context);
  return STATUS_SUCCESS;
}
static ULONG PanelPower;
NTSTATUS AdmissionDdiSetPowerState(PVOID Context, ULONG Uid,
                                   DEVICE_POWER_STATE State,
                                   POWER_ACTION Action) {
  CHECK(Uid == 0 || Uid == DISPLAY_ADAPTER_HW_ID);
  Note(8, Uid, State);
  PanelPower = (ULONG)State;
  return STATUS_SUCCESS;
}
BOOLEAN AdmissionDdiInterruptRoutine(PVOID Context, ULONG Message) {
  CHECK(Message <= 1 && (Second != 0 || K.Irql == DEVICE_LEVEL));
  return FALSE;
}
NTSTATUS AdmissionDdiControlInterrupt(CONST HANDLE Context,
                                      CONST DXGK_INTERRUPT_TYPE Type,
                                      BOOLEAN Enable) {
  Note(9, Type, Enable);
  S.Vsync = Enable;
  return STATUS_SUCCESS;
}
NTSTATUS AdmissionDdiGetStandardAllocationDriverData(
    HANDLE Adapter, DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *Args) {
  const D3DKMDT_SHAREDPRIMARYSURFACEDATA *p =
      Args->pCreateSharedPrimarySurfaceData;

  Note(10, Args->StandardAllocationType, 0);
  if (Args->StandardAllocationType ==
          D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE &&
      Args->pAllocationPrivateDriverData != NULL)
    CHECK(p->VidPnSourceId == 0 &&
          AdmissionScanoutSourceModeSupported(Panel, p->Width, p->Height,
                                              p->Width * 4));
  Args->AllocationPrivateDriverDataSize = sizeof(ADMISSION_ALLOCATION_DESCRIPTION);
  return STATUS_SUCCESS;
}
VOID AdmissionRecordDisplayDdi(PDEVICE_OBJECT Pdo, ULONG Id, ULONG Stage,
                               NTSTATUS Status) {}
VOID AdmissionRecordDisplayModes(ADMISSION_CONTEXT *C) {}
VOID AdmissionFlushSourceAddressReceipt(ADMISSION_CONTEXT *C) {}
VOID AdmissionDwmDdiProbeRecordWindows(ADMISSION_CONTEXT *C,
                                       const ADMISSION_DWM_DDI_EVENT *Event) {}
VOID AdmissionRecordMpoGate(ADMISSION_CONTEXT *C) {}
LONGLONG AdmissionMpoGateQpc(ADMISSION_CONTEXT *C) { return 0; }

/* ---- VidPN objects ------------------------------------------------------------------------------------------ */

#define MODES 200
typedef struct SOURCE_SET {
  ULONG Count, Pinned; /* index + 1 */
  D3DKMDT_VIDPN_SOURCE_MODE Mode[MODES];
  D3DKMDT_VIDPN_SOURCE_MODE *New; /* made by the driver, not added yet */
  LONG Held;
  BOOLEAN Panel;
} SOURCE_SET;
typedef struct TARGET_SET {
  ULONG Count, Pinned;
  D3DKMDT_VIDPN_TARGET_MODE Mode[MODES];
  D3DKMDT_VIDPN_TARGET_MODE *New;
  LONG Held;
  BOOLEAN Panel; /* of target 0 */
} TARGET_SET;
typedef struct VIDPN {
  ULONG Magic, Paths;
  D3DKMDT_VIDPN_PRESENT_PATH Path[TARGETS + 1];
  LONG PathHeld[TARGETS + 1];
  SOURCE_SET *Source[TARGETS];
  TARGET_SET *Target[TARGETS];
} VIDPN;
static LONG Objects; /* that the driver has to give back */
static ULONG ModeIds;
#define VIDPN_OF(h) ((VIDPN *)(h))
static ULONG Calls, FailCall; /* the call into Windows that fails */
#define WINDOWS_CALL()                                                         \
  do {                                                                         \
    CHECK(K.Irql == 0);                                                        \
    if (++Calls == FailCall)                                                   \
      return STATUS_NO_MEMORY;                                                 \
  } while (0)

static VIDPN *TheVidPn;

static NTSTATUS APIENTRY WNumPaths(IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
                                   OUT_PSIZE_T N) {
  *N = VIDPN_OF(H)->Paths;
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WNumFrom(IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
                                  IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID Id,
                                  OUT_PSIZE_T N) {
  WINDOWS_CALL();
  *N = 0;
  for (ULONG i = 0; i < VIDPN_OF(H)->Paths; i++)
    *N += VIDPN_OF(H)->Path[i].VidPnSourceId == Id;
  return *N != 0 ? STATUS_SUCCESS : STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY;
}
static NTSTATUS PathAt(VIDPN *v, ULONG i, const D3DKMDT_VIDPN_PRESENT_PATH **p) {
  if (i >= v->Paths) {
    *p = NULL;
    return STATUS_GRAPHICS_NO_MORE_ELEMENTS_IN_DATASET;
  }
  v->PathHeld[i]++;
  Objects++;
  *p = &v->Path[i];
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WAcquirePath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
    IN_CONST_D3DDDI_VIDEO_PRESENT_SOURCE_ID S0,
    IN_CONST_D3DDDI_VIDEO_PRESENT_TARGET_ID T0,
    DEREF_OUT_CONST_PPD3DKMDT_VIDPN_PRESENT_PATH P) {
  VIDPN *v = VIDPN_OF(H);

  WINDOWS_CALL();
  for (ULONG i = 0; i < v->Paths; i++)
    if (v->Path[i].VidPnSourceId == S0 && v->Path[i].VidPnTargetId == T0)
      return PathAt(v, i, P);
  return STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;
}
static NTSTATUS APIENTRY WFirstPath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
    DEREF_OUT_CONST_PPD3DKMDT_VIDPN_PRESENT_PATH P) {
  WINDOWS_CALL();
  return PathAt(VIDPN_OF(H), 0, P);
}
static ULONG IndexOf(VIDPN *v, const D3DKMDT_VIDPN_PRESENT_PATH *p) {
  const ULONG i = (ULONG)(p - v->Path);

  CHECK(i < v->Paths && v->PathHeld[i] > 0);
  return i;
}
static NTSTATUS APIENTRY WNextPath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
    IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH_CONST Of,
    DEREF_OUT_CONST_PPD3DKMDT_VIDPN_PRESENT_PATH P) {
  WINDOWS_CALL();
  return PathAt(VIDPN_OF(H), IndexOf(VIDPN_OF(H), Of) + 1, P);
}
static NTSTATUS APIENTRY WReleasePath(
    IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
    IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH_CONST P) {
  VIDPN_OF(H)->PathHeld[IndexOf(VIDPN_OF(H), P)]--;
  Objects--;
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WUpdatePath(IN_CONST_D3DKMDT_HVIDPNTOPOLOGY H,
                                     IN_CONST_PD3DKMDT_VIDPN_PRESENT_PATH P) {
  VIDPN *v = VIDPN_OF(H);

  WINDOWS_CALL();
  for (ULONG i = 0; i < v->Paths; i++)
    if (v->Path[i].VidPnSourceId == P->VidPnSourceId &&
        v->Path[i].VidPnTargetId == P->VidPnTargetId) {
      CHECK(P->VidPnTargetId == 0 || /* a pinned one is not asked */
            v->Path[i].ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED ||
            RtlEqualMemory(&v->Path[i].ContentTransformation.ScalingSupport,
                           &P->ContentTransformation.ScalingSupport,
                           sizeof(P->ContentTransformation.ScalingSupport)));
      v->Path[i].ContentTransformation.ScalingSupport =
          P->ContentTransformation.ScalingSupport;
      v->Path[i].ContentTransformation.RotationSupport =
          P->ContentTransformation.RotationSupport;
      return STATUS_SUCCESS;
    }
  CHECK(FALSE && "updates a path that does not exist");
  return STATUS_GRAPHICS_PATH_NOT_IN_TOPOLOGY;
}
static const DXGK_VIDPNTOPOLOGY_INTERFACE Topology = {
    .pfnGetNumPaths = WNumPaths,
    .pfnGetNumPathsFromSource = WNumFrom,
    .pfnAcquirePathInfo = WAcquirePath,
    .pfnAcquireFirstPathInfo = WFirstPath,
    .pfnAcquireNextPathInfo = WNextPath,
    .pfnUpdatePathSupportInfo = WUpdatePath,
    .pfnReleasePathInfo = WReleasePath,
};

/* Source and target mode sets have the same functions. */
#define MODE_SET(NAME, SET, HSET, MODE, CHECK_MODE)                            \
  static NTSTATUS APIENTRY W##NAME##Pinned(HSET H, const MODE **P) {           \
    SET *s = (SET *)H;                                                         \
    WINDOWS_CALL();                                                            \
    CHECK(s->Held > 0);                                                        \
    if (s->Pinned == 0) {                                                      \
      *P = NULL;                                                               \
      return STATUS_GRAPHICS_MODE_NOT_PINNED;                                  \
    }                                                                          \
    *P = &s->Mode[s->Pinned - 1];                                              \
    Objects++;                                                                 \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY W##NAME##Release(HSET H, const MODE *P) {           \
    SET *s = (SET *)H;                                                         \
    CHECK(P != NULL);                                                          \
    if (P == s->New) {                                                         \
      free(s->New);                                                            \
      s->New = NULL;                                                           \
    } else {                                                                   \
      CHECK(P >= s->Mode && P < s->Mode + s->Count);                           \
    }                                                                          \
    Objects--;                                                                 \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY W##NAME##New(HSET H, MODE **P) {                    \
    SET *s = (SET *)H;                                                         \
    WINDOWS_CALL();                                                            \
    CHECK(s->New == NULL);                                                     \
    s->New = malloc(sizeof(MODE));                                             \
    RtlFillMemory(s->New, sizeof(MODE), 0xcd);                                 \
    s->New->Id = ++ModeIds;                                                    \
    Objects++;                                                                 \
    *P = s->New;                                                               \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY W##NAME##Add(HSET H, MODE *const P) {               \
    SET *s = (SET *)H;                                                         \
    WINDOWS_CALL();                                                            \
    CHECK(P == s->New && P->Id == ModeIds && s->Count < MODES);                \
    CHECK_MODE(P, s->Panel);                                                          \
    for (ULONG i = 0; i < s->Count; i++)                                       \
      if (Same##NAME(&s->Mode[i], P))                                          \
        return STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET;                        \
    s->Mode[s->Count++] = *P;                                                  \
    free(s->New);                                                              \
    s->New = NULL;                                                             \
    Objects--;                                                                 \
    return STATUS_SUCCESS;                                                     \
  }

static VOID CheckSourceMode(const D3DKMDT_VIDPN_SOURCE_MODE *m,
                            BOOLEAN panel) {
  const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g = &m->Format.Graphics;

  CHECK(m->Type == D3DKMDT_RMT_GRAPHICS && g->PrimSurfSize.cx != 0 &&
        g->PrimSurfSize.cy != 0 && g->Stride >= g->PrimSurfSize.cx * 4 &&
        g->VisibleRegionSize.cx == g->PrimSurfSize.cx &&
        g->VisibleRegionSize.cy == g->PrimSurfSize.cy);
}
static BOOLEAN SameSource(const D3DKMDT_VIDPN_SOURCE_MODE *a,
                          const D3DKMDT_VIDPN_SOURCE_MODE *b) {
  return a->Format.Graphics.PrimSurfSize.cx == b->Format.Graphics.PrimSurfSize.cx &&
         a->Format.Graphics.PrimSurfSize.cy == b->Format.Graphics.PrimSurfSize.cy &&
         a->Format.Graphics.PixelFormat == b->Format.Graphics.PixelFormat;
}
static BOOLEAN Near(ULONGLONG a, ULONGLONG b) {
  return a > b ? (a - b) * 1000 <= a : (b - a) * 1000 <= b;
}
/* The numbers of a signal must belong together. */
static VOID CheckSignal(const D3DKMDT_VIDEO_SIGNAL_INFO *s) {
  ULONGLONG lines;

  CHECK(s->TotalSize.cx > s->ActiveSize.cx && s->TotalSize.cy > s->ActiveSize.cy);
  CHECK(s->VSyncFreq.Denominator != 0 && s->HSyncFreq.Denominator != 0 &&
        s->VSyncFreq.Numerator != 0);
  CHECK(s->ScanLineOrdering == D3DDDI_VSSLO_PROGRESSIVE);
  lines = (ULONGLONG)s->HSyncFreq.Numerator / s->HSyncFreq.Denominator;
  CHECK(Near(lines, (ULONGLONG)s->VSyncFreq.Numerator * s->TotalSize.cy /
                        s->VSyncFreq.Denominator));
  CHECK(Near(s->PixelRate, lines * s->TotalSize.cx));
}
#define PREFERENCE(m) ((ULONG)(m)->WireFormatAndPreference.Value & 3u)
static VOID CheckTargetMode(const D3DKMDT_VIDPN_TARGET_MODE *m,
                            BOOLEAN panel) {
  const ULONG wire = m->WireFormatAndPreference.Value >> 2;

  CheckSignal(&m->VideoSignalInfo);
  /* One format is sent; the panel's code has never said which. */
  CHECK(panel || (wire != 0 && (wire & (wire - 1)) == 0));
  /* What Windows has set there means "none"; the driver must not touch it. */
  CHECK(m->MinimumVSyncFreq.Numerator == 0xcdcdcdcd);
  CHECK(PREFERENCE(m) == D3DKMDT_MP_PREFERRED ||
        PREFERENCE(m) == D3DKMDT_MP_NOTPREFERRED);
}
static BOOLEAN SameSignal(const D3DKMDT_VIDEO_SIGNAL_INFO *a,
                          const D3DKMDT_VIDEO_SIGNAL_INFO *b) {
  return a->ActiveSize.cx == b->ActiveSize.cx &&
         a->ActiveSize.cy == b->ActiveSize.cy &&
         a->TotalSize.cx == b->TotalSize.cx &&
         a->TotalSize.cy == b->TotalSize.cy &&
         (ULONGLONG)a->VSyncFreq.Numerator * b->VSyncFreq.Denominator ==
             (ULONGLONG)b->VSyncFreq.Numerator * a->VSyncFreq.Denominator;
}
static BOOLEAN SameTarget(const D3DKMDT_VIDPN_TARGET_MODE *a,
                          const D3DKMDT_VIDPN_TARGET_MODE *b) {
  return SameSignal(&a->VideoSignalInfo, &b->VideoSignalInfo);
}
MODE_SET(Source, SOURCE_SET, D3DKMDT_HVIDPNSOURCEMODESET CONST,
         D3DKMDT_VIDPN_SOURCE_MODE, CheckSourceMode)
MODE_SET(Target, TARGET_SET, D3DKMDT_HVIDPNTARGETMODESET CONST,
         D3DKMDT_VIDPN_TARGET_MODE, CheckTargetMode)

static const DXGK_VIDPNSOURCEMODESET_INTERFACE SourceModes = {
    .pfnAcquirePinnedModeInfo = (PVOID)WSourcePinned,
    .pfnReleaseModeInfo = (PVOID)WSourceRelease,
    .pfnCreateNewModeInfo = (PVOID)WSourceNew,
    .pfnAddMode = (PVOID)WSourceAdd,
};
static const DXGK_VIDPNTARGETMODESET_INTERFACE TargetModes = {
    .pfnAcquirePinnedModeInfo = (PVOID)WTargetPinned,
    .pfnReleaseModeInfo = (PVOID)WTargetRelease,
    .pfnCreateNewModeInfo = (PVOID)WTargetNew,
    .pfnAddMode = (PVOID)WTargetAdd,
};

static NTSTATUS APIENTRY WTopology(
    IN_CONST_D3DKMDT_HVIDPN H, OUT_PD3DKMDT_HVIDPNTOPOLOGY T0,
    DEREF_OUT_CONST_PPDXGK_VIDPNTOPOLOGY_INTERFACE I) {
  WINDOWS_CALL();
  *T0 = (D3DKMDT_HVIDPNTOPOLOGY)H;
  *I = &Topology;
  return STATUS_SUCCESS;
}
#define VIDPN_SETS(NAME, FIELD, SET, HSET, IDTYPE, ITYPE, TABLE)               \
  static BOOLEAN In##NAME(const VIDPN *v, ULONG id) {                          \
    for (ULONG i = 0; i < v->Paths; i++)                                       \
      if (v->Path[i].VidPn##NAME##Id == id)                                    \
        return TRUE;                                                           \
    return FALSE;                                                              \
  }                                                                            \
  static NTSTATUS APIENTRY WAcquire##NAME(const D3DKMDT_HVIDPN H,              \
                                          const IDTYPE Id, HSET *Set,          \
                                          const ITYPE **I) {                   \
    VIDPN *v = VIDPN_OF(H);                                                    \
    WINDOWS_CALL();                                                            \
    CHECK(In##NAME(v, Id));                                                    \
    v->FIELD[Id]->Held++;                                                      \
    Objects++;                                                                 \
    *Set = (HSET)v->FIELD[Id];                                                 \
    *I = &TABLE;                                                               \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY WRelease##NAME(const D3DKMDT_HVIDPN H,              \
                                          const HSET Set) {                    \
    VIDPN *v = VIDPN_OF(H);                                                    \
    SET *s = (SET *)Set;                                                       \
    CHECK(s->Held > 0 && s->New == NULL);                                      \
    s->Held--;                                                                 \
    Objects--;                                                                 \
    for (ULONG i = 0; i < TARGETS; i++)                                        \
      if (v->FIELD[i] == s)                                                    \
        return STATUS_SUCCESS;                                                 \
    free(s); /* never assigned */                                              \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY WCreate##NAME(const D3DKMDT_HVIDPN H,               \
                                         const IDTYPE Id, HSET *Set,           \
                                         const ITYPE **I) {                    \
    SET *s;                                                                    \
    WINDOWS_CALL();                                                            \
    CHECK(In##NAME(VIDPN_OF(H), Id));                                          \
    s = calloc(1, sizeof(*s));                                                 \
    s->Held = 1;                                                               \
    s->Panel = Id == 0;                                                        \
    Objects++;                                                                 \
    *Set = (HSET)s;                                                            \
    *I = &TABLE;                                                               \
    return STATUS_SUCCESS;                                                     \
  }                                                                            \
  static NTSTATUS APIENTRY WAssign##NAME(const D3DKMDT_HVIDPN H,               \
                                         const IDTYPE Id, const HSET Set) {    \
    VIDPN *v = VIDPN_OF(H);                                                    \
    SET *s = (SET *)Set;                                                       \
    WINDOWS_CALL();                                                            \
    CHECK(In##NAME(v, Id) && s->Held == 1 && s->New == NULL &&                 \
          s->Count != 0);                                                      \
    CHECK(v->FIELD[Id]->Pinned == 0 && v->FIELD[Id]->Held == 0);               \
    free(v->FIELD[Id]);                                                        \
    v->FIELD[Id] = s;                                                          \
    s->Held = 0;                                                               \
    Objects--;                                                                 \
    return STATUS_SUCCESS;                                                     \
  }
VIDPN_SETS(Source, Source, SOURCE_SET, D3DKMDT_HVIDPNSOURCEMODESET,
           D3DDDI_VIDEO_PRESENT_SOURCE_ID, DXGK_VIDPNSOURCEMODESET_INTERFACE,
           SourceModes)
VIDPN_SETS(Target, Target, TARGET_SET, D3DKMDT_HVIDPNTARGETMODESET,
           D3DDDI_VIDEO_PRESENT_TARGET_ID, DXGK_VIDPNTARGETMODESET_INTERFACE,
           TargetModes)

static const DXGK_VIDPN_INTERFACE VidPnFunctions = {
    .Version = DXGK_VIDPN_INTERFACE_VERSION_V1,
    .pfnGetTopology = WTopology,
    .pfnAcquireSourceModeSet = (PVOID)WAcquireSource,
    .pfnReleaseSourceModeSet = (PVOID)WReleaseSource,
    .pfnCreateNewSourceModeSet = (PVOID)WCreateSource,
    .pfnAssignSourceModeSet = (PVOID)WAssignSource,
    .pfnAcquireTargetModeSet = (PVOID)WAcquireTarget,
    .pfnReleaseTargetModeSet = (PVOID)WReleaseTarget,
    .pfnCreateNewTargetModeSet = (PVOID)WCreateTarget,
    .pfnAssignTargetModeSet = (PVOID)WAssignTarget,
};
static NTSTATUS APIENTRY WindowsVidPnInterface(
    IN_CONST_D3DKMDT_HVIDPN H, IN_CONST_DXGK_VIDPN_INTERFACE_VERSION Version,
    DEREF_OUT_CONST_PPDXGK_VIDPN_INTERFACE I) {
  WINDOWS_CALL();
  CHECK(VIDPN_OF(H)->Magic == 0x11d1 && Version == DXGK_VIDPN_INTERFACE_VERSION_V1);
  *I = &VidPnFunctions;
  return STATUS_SUCCESS;
}

static VOID FreeVidPn(VIDPN *v) {
  for (ULONG i = 0; i < TARGETS; i++) {
    free(v->Source[i]);
    free(v->Target[i]);
  }
  free(v);
}
/* shows: source per target. */
static VIDPN *NewVidPn(const ULONG *shows) {
  VIDPN *v = calloc(1, sizeof(*v));

  v->Magic = 0x11d1;
  for (ULONG t = 0; t < TARGETS; t++) {
    v->Source[t] = calloc(1, sizeof(SOURCE_SET));
    v->Target[t] = calloc(1, sizeof(TARGET_SET));
  }
  for (ULONG k = 0; k < TARGETS; k++) {
    const ULONG t = (k + 1) % TARGETS; /* the panel is not the first path */

    if (shows[t] != DEX_NO_SOURCE) {
      D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[v->Paths++];

      p->VidPnSourceId = shows[t];
      p->VidPnTargetId = t;
      p->ContentTransformation.Scaling = D3DKMDT_VPPS_UNPINNED;
      p->ContentTransformation.Rotation = D3DKMDT_VPPR_UNPINNED;
      p->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
    }
  }
  return v;
}
static D3DKMDT_VIDPN_PRESENT_PATH *PathTo(VIDPN *v, ULONG t) {
  for (ULONG i = 0; i < v->Paths; i++)
    if (v->Path[i].VidPnTargetId == t)
      return &v->Path[i];
  return NULL;
}

/* ---- what the driver tells Windows ---------------------------------------------------------------------------- */

static struct {
  BOOLEAN Known[TARGETS], Asked[TARGETS], Connected[TARGETS], Changed;
  ULONG Indications;
  ULONG Dpcs;
} Child;

static NTSTATUS APIENTRY WIndicate(HANDLE Device, PDXGK_CHILD_STATUS Status) {
  CHECK(Device == DEVICE && K.Irql <= DISPATCH_LEVEL && K.Spins == 0);
  CHECK(!Unloading);
  CHECK(Status->Type == StatusConnection && Status->ChildUid >= 1 &&
        Status->ChildUid < TARGETS && Child.Known[Status->ChildUid]);
  CHECK(Child.Asked[Status->ChildUid]);
  Child.Indications++;
  Child.Changed = TRUE;
  Child.Connected[Status->ChildUid] = Status->HotPlug.Connected != 0;
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WAcpi(HANDLE Device, ULONG Uid,
                               PACPI_EVAL_INPUT_BUFFER_COMPLEX In, ULONG InSize,
                               PACPI_EVAL_OUTPUT_BUFFER Out, ULONG OutSize) {
  CHECK(!Unloading);
  CHECK(K.Irql == 0 && Device == DEVICE && Uid == 0xffffffffu);
  CHECK(In->Signature == ACPI_EVAL_INPUT_BUFFER_COMPLEX_SIGNATURE &&
        In->MethodName[0] == 'D' && In->MethodName[1] == 'R' &&
        In->MethodName[2] == 'S' && In->MethodName[3] == 'T' &&
        In->ArgumentCount == 1 && In->Size <= InSize &&
        In->Argument[0].Argument >= 1 && In->Argument[0].Argument <= PIPES &&
        OutSize >= sizeof(*Out));
  Out->Signature = ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE;
  Out->Length = sizeof(*Out);
  Out->Count = 1;
  Out->Argument[0].Type = ACPI_METHOD_ARGUMENT_INTEGER;
  Out->Argument[0].DataLength = 4;
  /* Lines are shared: another device interrupts in the middle of it. */
  Pulsing = (ULONG)In->Argument[0].Argument;
  /* Halted, and with the line low: nobody could answer it now. */
  CHECK(!Machine[Pulsing - 1]->Running() && !Machine[Pulsing - 1]->Line());
  AnyInterrupt();
  Pulsing = 0;
  Out->Argument[0].Argument =
      (ULONG)Machine[In->Argument[0].Argument - 1]->Pulse();
  return STATUS_SUCCESS;
}
static BOOLEAN NeedDpc; /* after a report Windows wants its own DPC */
static BOOLEAN APIENTRY WQueueDpc(HANDLE Device) {
  CHECK(!Unloading);
  Child.Dpcs++;
  NeedDpc = FALSE;
  return TRUE;
}
static NTSTATUS APIENTRY WSynchronize(HANDLE Device,
                                      PKSYNCHRONIZE_ROUTINE Routine,
                                      PVOID Context, ULONG Message,
                                      PBOOLEAN Value) {
  const KIRQL old = K.Irql;

  CHECK(!Unloading);
  CHECK(old <= DISPATCH_LEVEL && Message == 0 && K.Spins == 0);
  CHECK(Interrupts && "the adapter has stopped");
  K.Irql = DEVICE_LEVEL;
  *Value = Routine(Context);
  CHECK(K.Irql == DEVICE_LEVEL);
  K.Irql = old;
  return STATUS_SUCCESS;
}

/* A flip is shown on a target: every older picture of the source is free. */
static VOID Completed(ULONG target, ULONGLONG sequence) {
  SOURCE *s = &Source[Shows[target]];

  if (sequence <= s->Reported[target])
    return;
  s->Reported[target] = sequence;
  if (sequence <= s->Complete)
    return;
  s->Complete = sequence;
  s->Completions++;
  s->Waiting = s->Newest > sequence ? K.Clock : 0;
  for (ULONG b = 0; b < BUFFERS; b++)
    if (s->Buffer[b].Sequence != 0 && s->Buffer[b].Sequence < sequence)
      s->Buffer[b].Sequence = 0;
  CheckReads();
}
/* Another processor does something in the middle of a report. */
static BOOLEAN TwoProcessors;
static VOID OtherProcessor(VOID) {
  static BOOLEAN inside;
  const KIRQL old = K.Irql;

  if (!TwoProcessors || inside || Random(3) != 0)
    return;
  inside = TRUE;
  K.Irql = 0;
  (void)DevicesStep();
  (void)DevicesInterrupt();
  (void)RunTimers();
  (void)RunDpcs();
  if (S.HasNext)
    PanelSync();
  K.Irql = old;
  inside = FALSE;
}
static ULONGLONG RefusedId; /* of the flip that failed last */
static ULONGLONG NoId = 0; /* what a flip without planes is reported with */
static ULONG BlackReports, OffReports;
static ULONG NullSyncs; /* of a monitor, without an address */
static ULONGLONG OffAlone; /* a flip that only switches layer 1 off */
static VOID APIENTRY WNotify(IN_CONST_HANDLE Device,
                             IN_CONST_PDXGKARGCB_NOTIFY_INTERRUPT_DATA Data) {
  ULONG target;
  SOURCE *s;

  CHECK(Device == DEVICE && K.Irql == DEVICE_LEVEL && K.Spins == 0);
  CHECK(Interrupts && "the adapter has stopped");
  OtherProcessor();
  if (Data->InterruptType == DXGK_INTERRUPT_CRTC_VSYNC) {
    const ULONGLONG address = (ULONGLONG)Data->CrtcVsync.PhysicalAddress.QuadPart;
    ULONGLONG newest = 0;

    target = Data->CrtcVsync.VidPnTargetId;
    CHECK(target < TARGETS && (target == 0 || VsyncOn));
    NeedDpc = NeedDpc || target != 0;
    if (Shows[target] == DEX_NO_SOURCE)
      return;
    NullSyncs += target != 0 && address == 0;
    s = &Source[Shows[target]];
    s->Syncs[target]++;
    for (ULONG i = 0; i < 64; i++)
      if (s->Flip[i].Sequence != 0 && !s->Flip[i].HasId &&
          s->Flip[i].Address == address && s->Flip[i].Sequence > newest)
        newest = s->Flip[i].Sequence;
    if (newest != 0)
      Completed(target, newest);
    return;
  }
  CHECK(Data->InterruptType ==
        DXGK_INTERRUPT_CRTC_VSYNC_WITH_MULTIPLANE_OVERLAY2);
  target = Data->CrtcVsyncWithMultiPlaneOverlay2.VidPnTargetId;
  const ULONG planes =
      Data->CrtcVsyncWithMultiPlaneOverlay2.MultiPlaneOverlayVsyncInfoCount;
  const DXGK_MULTIPLANE_OVERLAY_VSYNC_INFO2 *plane =
      Data->CrtcVsyncWithMultiPlaneOverlay2.pMultiPlaneOverlayVsyncInfo;

  CHECK(target < TARGETS && planes >= 1 && planes <= 2);
  CHECK(target == 0 || VsyncOn);
  NeedDpc = NeedDpc || target != 0;
  CHECK(RefusedId == 0 || plane->PresentId != RefusedId);
  if (Shows[target] == DEX_NO_SOURCE)
    return;
  s = &Source[Shows[target]];
  s->Syncs[target]++;
  if (planes == 1 && plane->PresentId == NoId) {
    /* Only when no screen of this source shows a picture any more; the panel
     * has said so itself. */
    CHECK(plane->LayerIndex == 0);
    CHECK((Shows[0] != Shows[target] && target != 0) || !S.Off);
    for (ULONG t = 1; t < TARGETS; t++)
      CHECK(Shows[t] != Shows[target] || !Machine[t - 1]->Showing());
    BlackReports++;
    return;
  }
  if (planes == 1 && plane->LayerIndex == 1) {
    CHECK(OffAlone != 0 && plane->PresentId == OffAlone);
    OffReports++;
    return;
  }
  for (ULONG i = 0; i < 64; i++)
    if (s->Flip[i].Sequence != 0 && s->Flip[i].HasId &&
        s->Flip[i].Id == plane->PresentId) {
      /* Every plane that the flip listed is told, and no other. */
      CHECK(plane->LayerIndex == 0 &&
            planes == (s->Flip[i].Off != 0 ? 2u : 1u));
      CHECK(planes == 1 || (plane[1].LayerIndex == 1 &&
                            plane[1].PresentId == s->Flip[i].Off));
      CHECK(s->Flip[i].Sequence >= s->Reported[target]); /* never backwards */
      Completed(target, s->Flip[i].Sequence);
    }
}

/* ---- Windows flips ------------------------------------------------------------------------------------------------- */

static VOID MakeBuffers(ULONG n, ULONG width, ULONG height, D3DDDIFORMAT format) {
  SOURCE *s = &Source[n];

  if (s->Ready && s->Width == width && s->Height == height &&
      s->Format == (ULONG)format)
    return;
  /* New allocations; the old ones are freed when no screen reads them, which
   * the check of the reads proves when their place is taken again. */
  s->Ready = TRUE;
  s->Width = width;
  s->Height = height;
  s->Format = (ULONG)format;
  for (ULONG b = 0; b < BUFFERS; b++) {
    BUFFER *p = &s->Buffer[b];

    RtlZeroMemory(p, sizeof(*p));
    p->Handle.Object.Magic = ADMISSION_ALLOCATION_OBJECT_MAGIC;
    p->Handle.ScanoutCapable = 1;
    CHECK(AdmissionAllocationDescribe(width, height, 4,
                                      ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE,
                                      (UINT)format, 0,
                                      &p->Handle.Object.Description));
    p->Address = SEGMENT_BASE + (n * BUFFERS + b) * 0x2000000ull;
    CHECK(p->Handle.Object.Description.Size <= 0x2000000);
  }
}

static NTSTATUS Flip(ULONG n) {
  SOURCE *s = &Source[n];
  const ULONGLONG id = ++PresentIds;
  ULONG b = Random(BUFFERS), slot;
  const KIRQL old = K.Irql;
  NTSTATUS status;

  for (ULONG i = 0; s->Buffer[b].Sequence != 0; i++, b = (b + 1) % BUFFERS)
    if (i == BUFFERS)
      return STATUS_DEVICE_BUSY;
  s->Buffer[b].Sequence = ++Sequence;
  if (s->Newest == s->Complete)
    s->Waiting = K.Clock;
  slot = (ULONG)(Sequence % 64);
  s->Flip[slot].Sequence = Sequence;
  s->Flip[slot].Id = id;
  s->Flip[slot].HasId = !Legacy;
  s->Flip[slot].Off = 0;
  s->Flip[slot].Address = s->Buffer[b].Address;
  s->Newest = Sequence;
  if (Random(3) == 0)
    K.Irql = DEVICE_LEVEL;
  if (Legacy) {
    DXGKARG_SETVIDPNSOURCEADDRESS a;

    RtlZeroMemory(&a, sizeof(a));
    a.VidPnSourceId = n;
    a.PrimarySegment = 2;
    a.PrimaryAddress.QuadPart = (LONGLONG)s->Buffer[b].Address;
    a.hAllocation = &s->Buffer[b].Handle;
    a.Flags.FlipOnNextVSync = 1;
    status = Ddi.DxgkDdiSetVidPnSourceAddress(Panel, &a);
    CHECK(a.VidPnSourceId == n);
  } else {
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 a;
    DXGK_MULTIPLANE_OVERLAY_PLANE3 plane, off, *planes[2] = {&plane, &off};
    DXGK_PRIMARYCONTEXTDATA primary, *primaries[1] = {&primary};

    RtlZeroMemory(&a, sizeof(a));
    RtlZeroMemory(&plane, sizeof(plane));
    RtlZeroMemory(&off, sizeof(off));
    RtlZeroMemory(&primary, sizeof(primary));
    a.VidPnSourceId = n;
    a.PlaneCount = 1;
    /* The panel's code in this build takes one plane. */
    if (Shows[0] != n && Random(4) == 0) {
      a.PlaneCount = 2;
      off.LayerIndex = 1;
      off.PresentId = s->Flip[slot].Off = ++PresentIds;
      off.OutputFlags.Value = 0xff;
    }
    a.ppPlanes = planes;
    a.OutputFlags.Value = 0xff;
    plane.PresentId = id;
    plane.InputFlags.Enabled = 1;
    plane.InputFlags.FlipOnNextVSync = 1;
    plane.ContextCount = 1;
    plane.ppContextData = primaries;
    primary.hAllocation = &s->Buffer[b].Handle;
    primary.SegmentId = 2;
    primary.SegmentAddress.QuadPart = (LONGLONG)s->Buffer[b].Address;
    status = Ddi.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(Panel, &a);
    CHECK(a.VidPnSourceId == n);
    if (NT_SUCCESS(status))
      CHECK(a.OutputFlags.Value == 0 && off.OutputFlags.Value == 0);
  }
  K.Irql = old;
  if (!NT_SUCCESS(status)) {
    /* It never went to a screen. */
    RefusedId = id;
    CHECK(s->Flip[slot].Sequence > s->Complete);
    s->Flip[slot].Sequence = 0;
    s->Buffer[b].Sequence = 0;
    s->Newest = s->Complete;
    for (ULONG i = 0; i < BUFFERS; i++)
      if (s->Buffer[i].Sequence > s->Newest)
        s->Newest = s->Buffer[i].Sequence;
    if (s->Newest == s->Complete)
      s->Waiting = 0;
  }
  CheckReads();
  return status;
}

static ULONG Screens(ULONG source) {
  ULONG n = 0;

  for (ULONG t = 0; t < TARGETS; t++)
    n += Shows[t] == source;
  return n;
}

static VOID WindowsStep(VOID) {
  CheckReads();
  CHECK(!NeedDpc);
  if (K.Clock >= S.Due)
    PanelSync();
  for (ULONG n = 0; n < TARGETS; n++) {
    SOURCE *s = &Source[n];
    ULONG waiting = 0;

    if (s->Waiting != 0 && K.Clock - s->Waiting > s->MaxGap)
      s->MaxGap = K.Clock - s->Waiting;
    if (!Flipping || !VsyncOn || n == Holding || Panel == NULL || Screens(n) == 0 || !s->Ready || !s->Visible)
      continue;
    for (ULONG b = 0; b < BUFFERS; b++)
      waiting += s->Buffer[b].Sequence > s->Complete;
    if (waiting < 2 && !(waiting == 1 && S.HasNext))
      (void)Flip(n);
  }
}
/* Called when nothing is left to do: no message may lie unread. */
static ULONGLONG WindowsNext(VOID) {
  const DEX_ADAPTER *a = Panel != NULL ? DexFind(Panel) : NULL;

  for (ULONG i = 0; a != NULL && i < a->Units; i++) {
    const DEX_UNIT *u = a->Unit[i];

    CHECK(!u->Core.Listening || u->Core.InHead == u->Core.InTail ||
          K.Clock < K.Asleep);
  }
  return S.Due;
}
/* The firmware goes on while the driver holds its processor, and a silenced
 * pipe has nothing left that could interrupt. */
static VOID HighLevel(BOOLEAN ends) {
  if (!ends) {
    if (K.Chance != 0 && Random(8) == 0)
      for (ULONG p = 0; p < PIPES; p++)
        (void)Machine[p]->Step();
    (void)DevicesInterrupt(); /* just before the level was raised */
    return;
  }
  for (ULONG p = 0; p < PIPES; p++) {
    const DEX_UNIT *u = (const DEX_UNIT *)Attached[p];

    if (u != NULL && u->Quiet != 0)
      CHECK(!Machine[p]->Line() && !Machine[p]->Running());
  }
}

/* ---- the machine goes on ------------------------------------------------------------------------------------------------ */

static BOOLEAN DevicesStep(VOID) {
  BOOLEAN busy = FALSE;

  Attach();
  for (ULONG p = 0; p < PIPES; p++)
    busy = Machine[p]->Step() || busy;
  CheckReads();
  return busy;
}
static BOOLEAN DevicesInterrupt(VOID) {
  const KIRQL old = K.Irql;
  ULONG count = 0;

  /* Level-triggered: whoever was interrupted goes on when the line is low. */
  while (Interrupts && Panel != NULL &&
         (Machine[0]->Line() || Machine[1]->Line())) {
    CHECK(++count < 5000 && "the line stays up");
    K.Irql = DEVICE_LEVEL;
    (void)Ddi.DxgkDdiInterruptRoutine(Panel, Random(5));
    CHECK(K.Irql == DEVICE_LEVEL && K.Spins == 0);
    K.Irql = old;
  }
  return count != 0;
}
/* The line belongs to several devices: the routine is asked for all. */
static VOID AnyInterrupt(VOID) {
  const KIRQL old = K.Irql;

  if (!Interrupts || Panel == NULL)
    return;
  K.Irql = DEVICE_LEVEL;
  (void)Ddi.DxgkDdiInterruptRoutine(Panel, 0);
  CHECK(K.Irql == DEVICE_LEVEL && K.Spins == 0);
  K.Irql = old;
}
static ULONGLONG DevicesNext(VOID) {
  const ULONGLONG a = Machine[0]->Next(), b = Machine[1]->Next();

  return a == 0 || (b != 0 && b < a) ? b : a;
}
static VOID DevicesClock(ULONGLONG now) {
  for (ULONG p = 0; p < PIPES; p++)
    Machine[p]->SetClock(now);
}

/* ---- begin and end ------------------------------------------------------------------------------------------------------------ */

static union {
  CM_RESOURCE_LIST L;
  UCHAR Bytes[4096];
} Rows;
static VOID Row(UCHAR type, USHORT flags, ULONGLONG start, ULONG length) {
  CM_PARTIAL_RESOURCE_LIST *p = &Rows.L.List[0].PartialResourceList;
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d = &p->PartialDescriptors[p->Count++];

  RtlZeroMemory(d, sizeof(*d));
  d->Type = type;
  d->Flags = flags;
  if (type == CmResourceTypeInterrupt) {
    d->u.Interrupt.Vector = (ULONG)start;
  } else {
    d->u.Memory.Start.QuadPart = (LONGLONG)start;
    d->u.Memory.Length = length;
  }
}
static ULONG RowsOfPipes = PIPES, SwitchTo = 1;
static BOOLEAN OnlyPanel; /* one source, one target, as without monitors */
static NTSTATUS APIENTRY WInformation(HANDLE Device, PDXGK_DEVICE_INFO I) {
  RtlZeroMemory(I, sizeof(*I));
  I->TranslatedResourceList = &Rows.L;
  return STATUS_SUCCESS;
}

static ULONG Sources, Children;
static NTSTATUS StartAdapter(VOID) {
  static DXGK_START_INFO info;
  DXGKRNL_INTERFACE w;
  NTSTATUS status;

  RtlZeroMemory(&w, sizeof(w));
  w.Size = sizeof(w);
  w.DeviceHandle = DEVICE;
  w.DxgkCbGetDeviceInformation = WInformation;
  w.DxgkCbEvalAcpiMethod = WAcpi;
  w.DxgkCbIndicateChildStatus = WIndicate;
  w.DxgkCbQueueDpc = WQueueDpc;
  w.DxgkCbSynchronizeExecution = WSynchronize;
  w.DxgkCbNotifyInterrupt = (PVOID)WNotify;
  w.DxgkCbQueryVidPnInterface = WindowsVidPnInterface;
  if (K.Threads == PortsRace) /* else nobody has stopped it */
    RtlZeroMemory(&Child, sizeof(Child));
  Interrupts = TRUE; /* Windows connects it before StartDevice */
  Sources = Children = 9;
  status = Ddi.DxgkDdiStartDevice(Panel, &info, &w, &Sources, &Children);
  CHECK(Panel->Interface.DxgkCbGetDeviceInformation == WInformation);
  return status;
}

/* What Windows asks after a start. */
static VOID AskChildren(VOID) {
  DXGK_CHILD_DESCRIPTOR list[TARGETS + 1];

  CHECK(Ddi.DxgkDdiQueryChildRelations(Panel, list,
                                       (Children + 1) * sizeof(list[0])) ==
        STATUS_SUCCESS);
  CHECK(Children == 1 ||
        Ddi.DxgkDdiQueryChildRelations(Panel, list,
                                       Children * sizeof(list[0])) ==
            STATUS_BUFFER_TOO_SMALL);
  for (ULONG i = 0; i < Children; i++) {
    DXGK_CHILD_STATUS status;

    CHECK(list[i].ChildUid == i && list[i].ChildDeviceType == TypeVideoOutput);
    CHECK(list[i].ChildCapabilities.Type.VideoOutput.InterfaceTechnology ==
          (i == 0 ? D3DKMDT_VOT_INTERNAL : D3DKMDT_VOT_DISPLAYPORT_EXTERNAL));
    Child.Known[i] = TRUE;
    RtlZeroMemory(&status, sizeof(status));
    status.Type = StatusConnection;
    status.ChildUid = i;
    Child.Asked[i] = TRUE;
    CHECK(Ddi.DxgkDdiQueryChildStatus(Panel, &status, FALSE) == STATUS_SUCCESS);
    if (!Child.Changed)
      Child.Connected[i] = status.HotPlug.Connected != 0;
  }
  CHECK(list[Children].ChildDeviceType == TypeUninitialized);
  CHECK(Child.Connected[0]);
}

static VOID Vsync(BOOLEAN on) {
  VsyncOn = VsyncOn || on;
  CHECK(Ddi.DxgkDdiControlInterrupt(Panel, DXGK_INTERRUPT_CRTC_VSYNC, on) ==
        STATUS_SUCCESS);
  VsyncOn = on;
}

static WCHAR ServicePath[] = L"\\Registry\\Machine\\Service";
static VOID NewWorld(ULONG seed, ULONG chance) {
  UNICODE_STRING path = {sizeof(ServicePath) - 2, sizeof(ServicePath), ServicePath};

  CHECK(K.Pool == 0 && Contiguous == 0 && Mappings == 0 && Self == 0);
  K.Random = seed * 2654435761u + 1;
  K.Chance = chance;
  K.Allocations = K.FailAt = Calls = FailCall = 0;
  RtlZeroMemory(Port, sizeof(Port));
  RtlZeroMemory(Source, sizeof(Source));
  if (!KeepReceipts)
    RtlZeroMemory(Receipts, sizeof(Receipts));
  RtlZeroMemory(&PanelTrace, sizeof(PanelTrace));
  RtlZeroMemory(&Rows, sizeof(Rows));
  Port[0].Exists = Port[1].Exists = TRUE;
  Port[0].Epoch = Port[1].Epoch = 0;
  NextHigh = NextLow = 0;
  Flipping = Legacy = Expired = VsyncOn = NeedDpc = TwoProcessors = FALSE;
  RefusedId = 0;
  Sequence = PresentIds = 0;
  ViewPhysical = SEGMENT_PHYSICAL;
  for (ULONG t = 0; t < TARGETS; t++)
    Shows[t] = DEX_NO_SOURCE;
  for (ULONG p = 0; p < PIPES; p++)
    Machine[p]->Boot();
  MakeTable();
  MakeMemory();
  SetClock(K.Clock + 1);
  Rows.L.Count = 1;
  Rows.L.List[0].PartialResourceList.Version = 1;
  Row(CmResourceTypeInterrupt, 0, 101, 0);
  for (ULONG n = 0; n < RowsOfPipes; n++) {
    const DCP_TABLE_PIPE *p = &T.P[n];

    Row(CmResourceTypeMemory, 0, p->Block[DcpBlockFirmwareDart].Base, 0x4000);
    Row(CmResourceTypeMemory, 0, p->Block[DcpBlockDisplayDart].Base, 0x4000);
    Row(CmResourceTypeMemory, 0, p->Block[DcpBlockCpu].Base, 0x10000);
    Row(CmResourceTypeInterrupt, 0, 200 + 2 * n, 0);
    Row(CmResourceTypeInterrupt, 0, 201 + 2 * n, 0);
  }
  Switch = SwitchTo;
  CHECK(DriverEntry((PDRIVER_OBJECT)0x1234, &path) == STATUS_SUCCESS);
  Panel = calloc(1, sizeof(*Panel));
}
static VOID Begin(ULONG seed, ULONG chance) {
  NewWorld(seed, chance);
  CHECK(StartAdapter() == STATUS_SUCCESS);
  CHECK(Sources == TARGETS && Children == TARGETS);
  CHECK(Receipt(L"Wom1DisplayExtStart") == 0 &&
        Receipt(L"Wom1DisplayExtPipes") == PIPES);
  AskChildren();
  Vsync(TRUE);
}

static VOID StopAdapter(VOID) {
  Flipping = FALSE;
  CHECK(Ddi.DxgkDdiStopDevice(Panel) == STATUS_SUCCESS);
  for (ULONG t = 0; t < TARGETS; t++)
    Shows[t] = DEX_NO_SOURCE;
  CHECK(K.Threads == PortsRace && Arrivals.Routine == NULL && K.Files == 0);
  for (ULONG i = 0; i < 2; i++)
    CHECK(Port[i].References == 0 && Port[i].Callback == NULL &&
          Port[i].Held == 0 && Port[i].Torn == 0);
  Interrupts = FALSE;
  Play(50 * MS); /* and it is quiet */
}
static VOID Remove(VOID) {
  AdapterThere = K.Pool != 0;
  CHECK(Ddi.DxgkDdiRemoveDevice(Panel) == STATUS_SUCCESS);
  Panel = NULL;
  for (ULONG p = 0; p < PIPES; p++)
    CHECK(Attached[p] == NULL);
  for (ULONG i = 0; i < 32; i++)
    CHECK(Dpcs[i] == NULL);
  for (ULONG i = 0; i < 16; i++)
    CHECK(KTimers[i].Timer == NULL);
  CHECK(K.Timers == 0 && K.Threads == 0 && Mappings == 0 && Objects == 0);
}
static VOID End(VOID) {
  StopAdapter();
  Remove();
  CHECK(K.Pool == 0 && Contiguous == 0);
}

/* ---- Windows changes the display ------------------------------------------------------------------------------------------------- */

static BOOLEAN Supported(VIDPN *v) {
  DXGKARG_ISSUPPORTEDVIDPN a;
  NTSTATUS status;

  a.hDesiredVidPn = (D3DKMDT_HVIDPN)v;
  a.IsVidPnSupported = 2;
  status = Ddi.DxgkDdiIsSupportedVidPn(Panel, &a);
  CHECK(Objects == 0 && K.Irql == 0);
  if (FailCall != 0 && !NT_SUCCESS(status))
    return FALSE;
  CHECK(status == STATUS_SUCCESS && a.IsVidPnSupported != 2);
  return a.IsVidPnSupported;
}
static NTSTATUS Enumerate(VIDPN *v, D3DKMDT_ENUMCOFUNCMODALITY_PIVOT_TYPE pivot,
                          ULONG source, ULONG target) {
  DXGKARG_ENUMVIDPNCOFUNCMODALITY a;
  NTSTATUS status;

  RtlZeroMemory(&a, sizeof(a));
  a.hConstrainingVidPn = (D3DKMDT_HVIDPN)v;
  a.EnumPivotType = pivot;
  a.EnumPivot.VidPnSourceId = source;
  a.EnumPivot.VidPnTargetId = target;
  status = Ddi.DxgkDdiEnumVidPnCofuncModality(Panel, &a);
  CHECK(Objects == 0 && K.Irql == 0 && Thread[0].Critical == 0);
  return status;
}

/* Every set that is not pinned has modes, every free path its bits. */
static VOID Offered(VIDPN *v) {
  for (ULONG i = 0; i < v->Paths; i++) {
    const D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[i];
    const D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT *s =
        &p->ContentTransformation.ScalingSupport;

    CHECK(v->Source[p->VidPnSourceId]->Count != 0);
    CHECK(v->Target[p->VidPnTargetId]->Count != 0);
    if (p->ContentTransformation.Scaling == D3DKMDT_VPPS_UNPINNED)
      CHECK(s->Identity || s->Centered || s->Stretched || s->AspectRatioCenteredMax);
    if (p->ContentTransformation.Rotation == D3DKMDT_VPPR_UNPINNED)
      CHECK(p->ContentTransformation.RotationSupport.Identity);
  }
}

static VOID Print(const VIDPN *v) {
  for (ULONG i = 0; i < v->Paths; i++) {
    const D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[i];
    const SOURCE_SET *s = v->Source[p->VidPnSourceId];
    const TARGET_SET *t = v->Target[p->VidPnTargetId];

    printf("  %u -> %u scaling %d rotation %d", p->VidPnSourceId,
           p->VidPnTargetId, p->ContentTransformation.Scaling,
           p->ContentTransformation.Rotation);
    if (s->Pinned != 0) {
      const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g =
          &s->Mode[s->Pinned - 1].Format.Graphics;

      printf(" source %ux%u format %d", g->PrimSurfSize.cx, g->PrimSurfSize.cy,
             g->PixelFormat);
    }
    if (t->Pinned != 0) {
      const D3DKMDT_VIDEO_SIGNAL_INFO *g =
          &t->Mode[t->Pinned - 1].VideoSignalInfo;

      printf(" target %ux%u rate %u/%u", g->ActiveSize.cx, g->ActiveSize.cy,
             g->VSyncFreq.Numerator, g->VSyncFreq.Denominator);
    }
    printf("\n");
  }
}
/* What was offered must be good. */
static VOID MustSupport(VIDPN *v, int line) {
  if (Supported(v))
    return;
  printf("line %d\n", line);
  Print(v);
  CHECK(FALSE && "offered, but not supported");
}
/* What Windows could ask for; it changes when a monitor comes or goes. */
static ULONG Monitors(VOID) {
  const DEX_ADAPTER *a = DexFind(Panel);
  ULONG sum = 0;

  for (ULONG i = 0; a != NULL && i < a->Units; i++)
    sum = sum * 1000 + a->Unit[i]->Modes.Count * 2 +
          (a->Unit[i]->Connected != 0);
  return sum;
}

/* Pins everything, as Windows does, by what was offered.  pick: 0 = the
 * largest size, else random. */
static DEX_SIZE Want; /* this size instead of the largest */
/* A "no" is right if a monitor went since the last question: FALSE. */
#define STILL(yes, line)                                                       \
  do {                                                                         \
    if (!(yes)) {                                                              \
      if (Monitors() != monitors)                                              \
        return FALSE;                                                          \
      MustSupport(v, line);                                                    \
      CHECK(FALSE && "a question has failed");                                 \
    }                                                                          \
  } while (0)
static BOOLEAN TryPin(VIDPN *v, BOOLEAN random) {
  const ULONG monitors = Monitors();

  STILL(Supported(v), __LINE__);
  STILL(Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0) == STATUS_SUCCESS, __LINE__);
  Offered(v);
  /* The question about one free set leaves that one alone. */
  for (ULONG i = 0; i < v->Paths; i++) {
    const ULONG n = v->Path[i].VidPnSourceId, k = v->Path[i].VidPnTargetId;
    const SOURCE_SET *s = v->Source[n];
    const TARGET_SET *t = v->Target[k];

    STILL(Enumerate(v, D3DKMDT_EPT_VIDPNSOURCE, n, k) == STATUS_SUCCESS, __LINE__);
    CHECK(v->Source[n] == s);
    t = v->Target[k];
    STILL(Enumerate(v, D3DKMDT_EPT_VIDPNTARGET, n, k) == STATUS_SUCCESS, __LINE__);
    CHECK(v->Target[k] == t);
  }
  /* Sometimes the monitors come first. */
  for (ULONG i = 0; random && Random(2) != 0 && i < v->Paths; i++) {
    D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[i];
    TARGET_SET *t = v->Target[p->VidPnTargetId];

    if (p->VidPnTargetId == 0)
      continue;
    t->Pinned = 1 + Random(t->Count);
    STILL(Supported(v), __LINE__);
    STILL(Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0) == STATUS_SUCCESS, __LINE__);
    Offered(v);
    if (p->ContentTransformation.ScalingSupport.Identity && Random(2) != 0) {
      p->ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
      STILL(Supported(v), __LINE__);
      STILL(Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0) == STATUS_SUCCESS, __LINE__);
      Offered(v);
    }
  }
  for (ULONG i = 0; i < v->Paths; i++) {
    D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[i];
    SOURCE_SET *s = v->Source[p->VidPnSourceId];
    TARGET_SET *t = v->Target[p->VidPnTargetId];
    ULONG best = 0;

    if (s->Pinned == 0) {
      for (ULONG m = 1; m < s->Count; m++)
        if (s->Mode[m].Format.Graphics.PrimSurfSize.cx *
                s->Mode[m].Format.Graphics.PrimSurfSize.cy >
            s->Mode[best].Format.Graphics.PrimSurfSize.cx *
                s->Mode[best].Format.Graphics.PrimSurfSize.cy)
          best = m;
      for (ULONG m = 0; Want.Width != 0 && m < s->Count; m++)
        if (s->Mode[m].Format.Graphics.PrimSurfSize.cx == Want.Width &&
            s->Mode[m].Format.Graphics.PrimSurfSize.cy == Want.Height &&
            s->Mode[m].Format.Graphics.PixelFormat == D3DDDIFMT_A8R8G8B8)
          best = m;
      s->Pinned = 1 + (random ? Random(s->Count) : best);
      STILL(Supported(v), __LINE__);
      STILL(Enumerate(v, D3DKMDT_EPT_VIDPNSOURCE, p->VidPnSourceId,
                      p->VidPnTargetId) == STATUS_SUCCESS, __LINE__);
      Offered(v);
      t = v->Target[p->VidPnTargetId];
    }
    if (t->Pinned == 0) {
      best = 0;
      for (ULONG m = 0; m < t->Count; m++)
        if (PREFERENCE(&t->Mode[m]) == D3DKMDT_MP_PREFERRED)
          best = m;
      t->Pinned = 1 + (random ? Random(t->Count) : best);
      /* The panel's code offers all its sizes also beside a pinned source, and
       * refuses the wrong ones here; so it does without monitors too. */
      if (p->VidPnTargetId == 0 && !Supported(v))
        t->Pinned = 1 + best;
      STILL(Supported(v), __LINE__);
      STILL(Enumerate(v, D3DKMDT_EPT_VIDPNTARGET, p->VidPnSourceId,
                      p->VidPnTargetId) == STATUS_SUCCESS, __LINE__);
      Offered(v);
    }
    /* The panel's code leaves its pivot out of account, so once without. */
    STILL(Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0) == STATUS_SUCCESS, __LINE__);
    if (p->ContentTransformation.Scaling != D3DKMDT_VPPS_UNPINNED) {
      p->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
      STILL(Supported(v), __LINE__);
    } else {
      const D3DKMDT_VIDPN_PRESENT_PATH_SCALING_SUPPORT b =
          p->ContentTransformation.ScalingSupport;
      D3DKMDT_VIDPN_PRESENT_PATH_SCALING list[4];
      ULONG n = 0;

      if (b.Identity)
        list[n++] = D3DKMDT_VPPS_IDENTITY;
      if (b.AspectRatioCenteredMax)
        list[n++] = D3DKMDT_VPPS_ASPECTRATIOCENTEREDMAX;
      if (b.Centered)
        list[n++] = D3DKMDT_VPPS_CENTERED;
      if (b.Stretched)
        list[n++] = D3DKMDT_VPPS_STRETCHED;
      CHECK(n != 0);
      p->ContentTransformation.Scaling = list[random ? Random(n) : 0];
      p->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
      STILL(Supported(v), __LINE__);
      STILL(Enumerate(v, D3DKMDT_EPT_SCALING, p->VidPnSourceId,
                      p->VidPnTargetId) == STATUS_SUCCESS, __LINE__);
    }
  }
  return TRUE;
}
static VOID PinAll(VIDPN *v, BOOLEAN random) { CHECK(TryPin(v, random)); }

/* The route of Windows' own books after a commit. */
static VOID NewRoute(const VIDPN *v, ULONG affected) {
  ULONG before[TARGETS];

  for (ULONG t = 0; t < TARGETS; t++)
    before[t] = Shows[t];
  for (ULONG t = 0; t < TARGETS; t++)
    if (affected == D3DDDI_ID_ALL || Shows[t] == affected)
      Shows[t] = DEX_NO_SOURCE;
  for (ULONG i = 0; i < v->Paths; i++)
    if (affected == D3DDDI_ID_ALL || v->Path[i].VidPnSourceId == affected)
      Shows[v->Path[i].VidPnTargetId] = v->Path[i].VidPnSourceId;
  for (ULONG t = 0; t < TARGETS; t++)
    if (Shows[t] != before[t] && Shows[t] != DEX_NO_SOURCE)
      Source[Shows[t]].Reported[t] = 0;
  for (ULONG n = 0; n < TARGETS; n++) {
    SOURCE *s = &Source[n];

    s->Waiting = s->Newest > s->Complete ? K.Clock : 0;
    s->MaxGap = 0;
  }
}
/* The panel is dark or not as Windows wants its source, and dark if only the
 * monitors have a path. */
static VOID Seen(VOID) {
  if (OnlyPanel || (Shows[0] == DEX_NO_SOURCE && Shows[1] == DEX_NO_SOURCE &&
                    Shows[2] == DEX_NO_SOURCE))
    return;
  if (Shows[0] == DEX_NO_SOURCE)
    /* Its code must not believe that a source is seen: when the display's power
     * comes back it would show the last picture it had (display_power). */
    CHECK(!S.Visible && !Panel->SourceVisible);
  else if (Source[Shows[0]].Said) /* before that the driver may choose */
    CHECK(S.Visible == Source[Shows[0]].Visible);
}
static NTSTATUS CommitOne(VIDPN *v, ULONG affected, BOOLEAN off) {
  const ULONGLONG begin = K.Clock;
  DXGKARG_COMMITVIDPN a;
  NTSTATUS status;

  RtlZeroMemory(&a, sizeof(a));
  a.hFunctionalVidPn = (D3DKMDT_HVIDPN)v;
  a.AffectedVidPnSourceId = affected;
  a.MonitorConnectivityChecks = D3DKMDT_MCC_IGNORE;
  a.Flags.PathPoweredOff = off;
  Holding = affected; /* Windows holds the flips of a source meanwhile */
  if (affected == D3DDDI_ID_ALL)
    Flipping = FALSE;
  status = Ddi.DxgkDdiCommitVidPn(Panel, &a);
  Holding = DEX_NO_SOURCE;
  CHECK(Objects == 0 && K.Irql == 0 && Thread[0].Critical == 0);
  CHECK(K.Clock - begin <= 2100 * MS);
  if (NT_SUCCESS(status))
    NewRoute(v, affected);
  Seen();
  Flipping = TRUE;
  CheckReads();
  return status;
}
static VOID Visibility(ULONG n, BOOLEAN on) {
  DXGKARG_SETVIDPNSOURCEVISIBILITY a = {n, on};

  CHECK(Ddi.DxgkDdiSetVidPnSourceVisibility(Panel, &a) == STATUS_SUCCESS);
  for (ULONG i = 0; i < TARGETS; i++)
    if (n == D3DDDI_ID_ALL || n == i)
      Source[i].Visible = on, Source[i].Said = TRUE;
  Seen();
}

static BOOLEAN SameBuffers(const VIDPN *v, const ULONG *shows) {
  for (ULONG t = 0; t < TARGETS; t++) {
    const SOURCE *s;
    const SOURCE_SET *set;
    const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g;

    if (shows[t] == DEX_NO_SOURCE)
      continue;
    s = &Source[shows[t]];
    set = v->Source[shows[t]];
    g = &set->Mode[set->Pinned - 1].Format.Graphics;
    if (!s->Ready || s->Width != g->PrimSurfSize.cx ||
        s->Height != g->PrimSurfSize.cy || s->Format != (ULONG)g->PixelFormat)
      return FALSE;
  }
  return TRUE;
}

/* A complete change of the display.  The pictures of a source with another
 * size are new allocations. */
static BOOLEAN KeepOn; /* never hides what has all its buffers */
static NTSTATUS Show(const ULONG *shows, BOOLEAN random) {
  VIDPN *v = NewVidPn(shows);
  const BOOLEAN all = Random(2) != 0;
  NTSTATUS status = STATUS_SUCCESS;
  ULONG before[TARGETS];
  BOOLEAN hide;

  RtlCopyMemory(before, Shows, sizeof(before));

  if (!TryPin(v, random)) {
    FreeVidPn(v); /* Windows begins again with the new monitors */
    return STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED;
  }
  /* Before a commit Windows switches the sources that change off.  No page
   * promises that, so sometimes it does not, when all buffers stay. */
  hide = !SameBuffers(v, shows) || (!KeepOn && Random(2) != 0);
  for (ULONG n = 0; hide && n < TARGETS; n++)
    if (Source[n].Visible)
      Visibility(n, FALSE);
  if (OnlyPanel) {
    status = CommitOne(v, 0, FALSE);
  } else if (all) {
    status = CommitOne(v, D3DDDI_ID_ALL, FALSE);
  } else {
    for (ULONG n = 0; n < TARGETS && NT_SUCCESS(status); n++)
      status = CommitOne(v, n, FALSE);
  }
  if (NT_SUCCESS(status)) {
    for (ULONG n = 0; n < TARGETS; n++)
      if (Screens(n) != 0) {
        const SOURCE_SET *s = v->Source[n];
        const D3DKMDT_GRAPHICS_RENDERING_FORMAT *g =
            &s->Mode[s->Pinned - 1].Format.Graphics;

        MakeBuffers(n, g->PrimSurfSize.cx, g->PrimSurfSize.cy, g->PixelFormat);
      }
    if (Random(3) == 0)
      Play(Random(900) * MS); /* the first picture is not ready yet */
    /* It comes while the source is hidden. */
    for (ULONG n = 0; n < TARGETS; n++)
      if (Screens(n) != 0) {
        const NTSTATUS first = Flip(n);

        CHECK(NT_SUCCESS(first) || (!hide && first == STATUS_DEVICE_BUSY));
        Visibility(n, TRUE);
      }
    if (shows[0] == DEX_NO_SOURCE &&
        (shows[1] != DEX_NO_SOURCE || shows[2] != DEX_NO_SOURCE))
      CHECK(!S.Visible); /* "second screen only": the panel is dark */
    for (ULONG t = 0; t < TARGETS; t++)
      CHECK(Shows[t] == shows[t]);
  } else {
    /* Commits before the failed one count.  A source with another screen gets
     * a new picture, as after every change. */
    for (ULONG t = 0; t < TARGETS; t++)
      if (Shows[t] != before[t] && Shows[t] != DEX_NO_SOURCE &&
          Source[Shows[t]].Ready)
        (void)Flip(Shows[t]);
  }
  if (TheVidPn != NULL)
    FreeVidPn(TheVidPn);
  TheVidPn = v;
  return status;
}

/* ---- stories ---------------------------------------------------------------------------------------------------------------------------- */

static VOID MonitorsIn(ULONG ports) {
  for (ULONG i = 0; i < 2; i++)
    if ((ports >> i & 1) != 0) {
      Cable(i, TRUE);
      Play(50 * MS);
      Plug(i, TRUE);
    }
  Play(5000 * MS);
}
static ULONG ConnectedTargets(VOID) {
  ULONG bits = 0;

  for (ULONG t = 0; t < TARGETS; t++)
    bits |= (ULONG)Child.Connected[t] << t;
  return bits;
}

static ULONG Asleep; /* a bit for each target whose monitor is off */

/* All sources that have a screen get their pictures through. */
static VOID Alive(ULONGLONG ms, ULONG perSecond) {
  ULONG before[TARGETS];

  for (ULONG n = 0; n < TARGETS; n++)
    before[n] = Source[n].Completions;
  Play(ms * MS);
  for (ULONG n = 0; n < TARGETS; n++)
    if (Screens(n) != 0 && Source[n].Visible) {
      const ULONG got = Source[n].Completions - before[n];

      if (got * 1000 < perSecond * ms)
        printf("source %u: %u pictures in %llu ms\n", n, got, ms);
      CHECK(got * 1000 >= perSecond * ms);
    }
  /* And the monitors show them. */
  for (ULONG t = 1; t < TARGETS; t++)
    if (Shows[t] != DEX_NO_SOURCE && Child.Connected[t] &&
        Source[Shows[t]].Visible)
      CHECK(!Machine[t - 1]->Showing() == (Asleep >> t & 1));
}

static VOID AskMonitor(ULONG t) {
  UCHAR edid[256];
  DXGK_DEVICE_DESCRIPTOR d;
  ULONG sum = 0;

  RtlZeroMemory(&d, sizeof(d));
  d.DescriptorLength = 128;
  d.DescriptorBuffer = edid;
  if (!Child.Connected[t]) {
    CHECK(Ddi.DxgkDdiQueryDeviceDescriptor(Panel, t, &d) ==
          STATUS_MONITOR_NO_DESCRIPTOR);
    return;
  }
  CHECK(Ddi.DxgkDdiQueryDeviceDescriptor(Panel, t, &d) == STATUS_SUCCESS);
  for (ULONG i = 0; i < 128; i++)
    sum += edid[i];
  CHECK(edid[0] == 0 && edid[1] == 0xff && edid[7] == 0 && (sum & 255) == 0);
  d.DescriptorOffset = 128u * (1u + edid[126]);
  CHECK(Ddi.DxgkDdiQueryDeviceDescriptor(Panel, t, &d) ==
        STATUS_MONITOR_NO_MORE_DESCRIPTOR_DATA);
}

/* The questions of Windows for every possible topology. */
static VOID Topologies(VOID) {
  ULONG shows[TARGETS], done = 0;

  Begin(1, 0);
  MonitorsIn(3);
  CHECK(ConnectedTargets() == 7);
  AskMonitor(1);
  AskMonitor(2);
  for (ULONG code = 0; code < 4 * 4 * 4; code++) {
    for (ULONG t = 0; t < TARGETS; t++) {
      const ULONG s = code >> 2 * t & 3;

      shows[t] = s == 3 ? DEX_NO_SOURCE : s;
    }
    for (ULONG round = 0; round < 12; round++) {
      VIDPN *v = NewVidPn(shows);

      Describe("topology %u round %u", code, round);
      PinAll(v, round != 0);
      done++;
      /* What was never offered is refused. */
      for (ULONG i = 0; i < v->Paths; i++) {
        D3DKMDT_VIDPN_PRESENT_PATH *p = &v->Path[i];
        const D3DKMDT_VIDPN_PRESENT_PATH path = *p;
        SOURCE_SET *s = v->Source[p->VidPnSourceId];
        D3DKMDT_VIDPN_SOURCE_MODE *m = &s->Mode[s->Pinned - 1];
        const D3DKMDT_VIDPN_SOURCE_MODE mode = *m;
        TARGET_SET *t = v->Target[p->VidPnTargetId];
        D3DKMDT_VIDPN_TARGET_MODE *g = &t->Mode[t->Pinned - 1];
        const D3DKMDT_VIDPN_TARGET_MODE signal = *g;

        if (p->VidPnTargetId != 0) {
          p->ContentTransformation.Rotation = D3DKMDT_VPPR_ROTATE90;
          CHECK(!Supported(v));
          *p = path;
          p->ContentTransformation.Scaling = D3DKMDT_VPPS_CUSTOM;
          CHECK(!Supported(v));
          *p = path;
          g->VideoSignalInfo.VSyncFreq.Numerator =
              g->VideoSignalInfo.VSyncFreq.Denominator * 47;
          CHECK(!Supported(v));
          *g = signal;
          /* More than the scaler can make smaller. */
          m->Format.Graphics.PrimSurfSize.cx =
              signal.VideoSignalInfo.ActiveSize.cx * 2 + 2;
          m->Format.Graphics.VisibleRegionSize = m->Format.Graphics.PrimSurfSize;
          CHECK(!Supported(v));
          *m = mode;
        }
        m->Format.Graphics.PixelFormat = D3DDDIFMT_R5G6B5;
        CHECK(!Supported(v));
        *m = mode;
        m->Type = D3DKMDT_RMT_TEXT;
        CHECK(!Supported(v));
        *m = mode;
        m->Format.Graphics.VisibleRegionSize.cx -= 8;
        CHECK(!Supported(v));
        *m = mode;
        CHECK(Supported(v));
      }
      FreeVidPn(v);
    }
  }
  /* A source or target that does not exist, and a target with two paths. */
  for (ULONG i = 0; i < 3; i++) {
    VIDPN *v;

    shows[0] = 0;
    shows[1] = 1;
    shows[2] = DEX_NO_SOURCE;
    v = NewVidPn(shows);
    if (i == 2) {
      v->Path[v->Paths] = *PathTo(v, 1);
      v->Path[v->Paths++].VidPnSourceId = 2;
    } else if (i == 1) {
      PathTo(v, 1)->VidPnTargetId = 7;
    }
    Describe("impossible topology %u", i);
    CHECK(Supported(v) == (i == 0));
    if (i != 0)
      CHECK(!NT_SUCCESS(Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0)));
    PathTo(v, 0)->VidPnTargetId = 0;
    FreeVidPn(v);
  }
  printf("%u ways to pin\n", done);
  End();
}

/* Any call into Windows may fail: nothing stays open, nothing is half done. */
static VOID FailedCalls(VOID) {
  static const ULONG shows[3][TARGETS] = {{0, 1, 2}, {1, 1, 0}, {0, 0, 0}};
  ULONG total = 0;

  Begin(2, 0);
  MonitorsIn(3);
  for (ULONG k = 0; k < 3; k++)
    for (ULONG kind = 0; kind < 3; kind++)
      for (ULONG n = 1;; n++) {
        VIDPN *v = NewVidPn(shows[k]);
        NTSTATUS status = STATUS_SUCCESS;

        Describe("call %u of question %u, topology %u, fails", n, kind, k);
        if (kind == 2) {
          PinAll(v, FALSE);
          CHECK(NT_SUCCESS(CommitOne(v, D3DDDI_ID_ALL, FALSE)));
        }
        Calls = 0;
        FailCall = n;
        if (kind == 0)
          (void)Supported(v);
        else if (kind == 1)
          status = Enumerate(v, D3DKMDT_EPT_NOPIVOT, 0, 0);
        else
          status = CommitOne(v, D3DDDI_ID_ALL, FALSE);
        CHECK(Calls < n || kind == 0 || !NT_SUCCESS(status));
        FailCall = 0;
        FreeVidPn(v);
        total++;
        if (Calls < n)
          break;
      }
  printf("%u failed calls\n", total);
  End();
}

/* Real pictures through every kind of route, and between any two of them. */
static VOID Routes(ULONG seed, ULONG chance, ULONG changes) {
  ULONG shows[TARGETS];

  Describe("routes, seed %u", seed);
  Begin(seed, chance);
  Legacy = seed % 3 == 0;
  shows[0] = 0;
  shows[1] = shows[2] = DEX_NO_SOURCE;
  CHECK(NT_SUCCESS(Show(shows, FALSE)));
  Alive(200, 50);
  MonitorsIn(3);
  CHECK(ConnectedTargets() == 7);
  for (ULONG i = 0; i < changes; i++) {
    const ULONG code = Random(64);

    for (ULONG t = 0; t < TARGETS; t++) {
      const ULONG s = code >> 2 * t & 3;

      shows[t] = s == 3 ? DEX_NO_SOURCE : s;
    }
    Describe("routes, seed %u, change %u: %x %x %x", seed, i, shows[0], shows[1],
             shows[2]);
    CHECK(Show(shows, Random(2) != 0) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(300, 20);
  }
  End();
}

/* ---- without a monitor -------------------------------------------------------------------------------------------------------------- */

static ULONGLONG PanelLife(BOOLEAN on, ULONG *count) {
  static const ULONG shows[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE};
  ULONGLONG hash;

  Describe("panel alone, switch %u", on);
  SwitchTo = on;
  NewWorld(3, 0);
  SwitchTo = 1;
  CHECK(StartAdapter() == STATUS_SUCCESS);
  CHECK(Sources == (on ? TARGETS : 1) && Children == Sources);
  AskChildren();
  Vsync(TRUE);
  Play(100 * MS);
  /* From here on both see the same. */
  K.Random = 4711;
  S.Due = K.Clock + PANEL_PERIOD;
  RtlZeroMemory(&PanelTrace, sizeof(PanelTrace));
  OnlyPanel = TRUE;
  for (ULONG i = 0; i < 12; i++) {
    CHECK(Show(shows, i != 0) == STATUS_SUCCESS);
    Play(120 * MS);
    Alive(100, 50);
    if (i % 3 == 1) { /* the screen goes dark and comes back */
      Visibility(0, FALSE);
      Play(50 * MS);
      CHECK(CommitOne(TheVidPn, 0, TRUE) == STATUS_SUCCESS);
      CHECK(Ddi.DxgkDdiSetPowerState(Panel, 0, PowerDeviceD3,
                                     PowerActionNone) == STATUS_SUCCESS);
      Play(50 * MS);
      CHECK(Ddi.DxgkDdiSetPowerState(Panel, 0, PowerDeviceD0,
                                     PowerActionNone) == STATUS_SUCCESS);
      CHECK(CommitOne(TheVidPn, 0, FALSE) == STATUS_SUCCESS);
      Visibility(0, TRUE);
      Play(100 * MS);
    }
    Legacy = !Legacy;
  }
  OnlyPanel = FALSE;
  hash = PanelTrace.Hash;
  *count = PanelTrace.Count;
  End();
  return hash;
}
/* The panel's code gets the very same calls with the switch on. */
static VOID PanelAlone(VOID) {
  ULONG a, b;
  const ULONGLONG off = PanelLife(FALSE, &a), on = PanelLife(TRUE, &b);

  printf("panel alone: %u calls\n", a);
  CHECK(a == b && off == on && a > 100);
}

/* ---- cables and devices ---------------------------------------------------------------------------------------------------------------- */

/* All is well again: new cables, every screen has its own picture. */
static VOID Settle(VOID) {
  static const ULONG all[TARGETS] = {0, 1, 2};

  for (ULONG i = 0; i < 2; i++) {
    Cable(i, FALSE);
    if (!Port[i].Exists)
      Arrive(&Port[i]);
  }
  Play(1500 * MS);
  MonitorsIn(3);
  CHECK(ConnectedTargets() == 7);
  CHECK(Show(all, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 40);
}

static VOID Pulled(VOID) {
  static const ULONG shows[TARGETS] = {0, 0, DEX_NO_SOURCE};

  Begin(5, 60);
  for (ULONG ms = 0; ms < 6000; ms += 90) {
    Describe("pulled after %u ms", ms);
    Cable(0, TRUE);
    Play(Random(60) * MS);
    Plug(0, TRUE);
    Play(ms * MS);
    if (Child.Connected[1]) {
      CHECK(Show(shows, TRUE) == STATUS_SUCCESS);
      Play(Random(300) * MS);
    }
    if (Random(2) != 0) {
      Plug(0, FALSE);
      Play(Random(100) * MS);
    }
    Cable(0, FALSE);
    Play(250 * MS);
    CHECK(Port[0].Held == 0); /* in time */
    Play(1200 * MS);
    CHECK(!Child.Connected[1]);
    if (TheVidPn != NULL)
      Alive(200, 40); /* the panel does not wait for anybody */
  }
  Settle();
  End();
}

/* The port's driver is removed and comes back. */
static VOID PortLeaves(VOID) {
  Begin(6, 60);
  for (ULONG i = 0; i < 24; i++) {
    PORT *p = &Port[i & 1];
    ULONG pipe;

    Describe("port leaves, round %u", i);
    Settle();
    pipe = p->Pipe;
    CHECK(p->Held != 0);
    Leave(p, (i & 2) != 0);
    Play((i & 4) != 0 ? 10 * MS : 2000 * MS);
    CHECK((i & 4) != 0 || !Child.Connected[pipe]);
    CHECK(Child.Connected[0]);
    Arrive(p);
  }
  for (ULONG i = 0; i < 24; i++) {
    PORT *p = &Port[i & 1];

    Describe("port stays, round %u", i);
    Settle();
    Stay(p);
    CHECK(p->Callback != NULL && p->Leaves != NULL && p->References == 1);
    Play((i & 4) != 0 ? 10 * MS : 2000 * MS);
  }
  for (ULONG i = 0; i < 4; i++) {
    Describe("port stays, not asked, round %u", i);
    Settle();
    Calms(&Port[i & 1]);
    CHECK(Port[i & 1].Callback != NULL && Port[i & 1].References == 1);
  }
  Settle();
  CHECK(Port[0].Held != 0 && Port[1].Held != 0);
  /* A port that does not talk to us may still go and come. */
  Describe("port refuses");
  Leave(&Port[0], FALSE);
  RefuseListen = TRUE;
  Arrive(&Port[0]);
  CHECK(Port[0].Leaves != NULL && Port[0].References == 0);
  Stay(&Port[0]);
  CHECK(Port[0].Leaves != NULL && Port[0].References == 0);
  RefuseListen = FALSE;
  Stay(&Port[0]);
  CHECK(Port[0].Callback != NULL);
  Leave(&Port[0], TRUE);
  RefuseListen = TRUE;
  Arrive(&Port[0]);
  RefuseListen = FALSE;
  End();
}

/* Everything at any time. */
static VOID Storm(ULONG seed, ULONG chance) {
  Describe("storm, seed %u", seed);
  Begin(seed, chance);
  Legacy = seed % 3 == 0;
  Settle();
  for (ULONG i = 0; i < 40; i++) {
    const ULONG n = Random(2), what = Random(11);
    PORT *p = &Port[n];

    Describe("storm, seed %u, event %u: %u on %u", seed, i, what, n);
    switch (what) {
    case 0:
      if (p->Exists)
        Cable(n, !p->Cable);
      break;
    case 1:
      if (p->Cable)
        Plug(n, !p->Plugged);
      break;
    case 2:
      if (p->Cable && p->Plugged)
        Pulse(n);
      break;
    case 3:
      if (p->Exists && Random(3) == 0)
        Stay(p);
      else if (p->Exists)
        Leave(p, Random(2) != 0);
      else
        Arrive(p);
      break;
    case 4:
    case 5: {
      ULONG shows[TARGETS];

      for (ULONG t = 0; t < TARGETS; t++) {
        const ULONG s = Random(4);

        shows[t] = s == 3 || !Child.Connected[t] ? DEX_NO_SOURCE : s;
      }
      if (!NT_SUCCESS(Show(shows, Random(2) != 0)))
        for (ULONG s = 0; s < TARGETS; s++)
          if (Source[s].Ready)
            Visibility(s, TRUE);
      break;
    }
    case 6: {
      const ULONG s = Random(TARGETS);

      /* Without any path at all the panel shows its old picture, as it does
       * without this driver's monitors. */
      if (Source[s].Ready && Screens(0) + Screens(1) + Screens(2) != 0)
        Visibility(s, !Source[s].Visible);
      break;
    }
    case 7:
      (void)Ddi.DxgkDdiSetPowerState(Panel, Random(TARGETS), PowerDeviceD0,
                                     PowerActionNone);
      break;
    case 8: {
      static const uint32_t kinds[] = {MachineDrop, MachineCrash, MachineLink,
                                       MachineUnplug, MachineRefuseSubmit,
                                       MachineAbort};

      Machine[n]->Fault(kinds[Random(6)], 1 + Random(20));
      break;
    }
    case 9:
      Machine[n]->Silent(Random(3) == 0);
      break;
    case 10:
      if (Random(4) != 0)
        break;
      StopAdapter();
      for (ULONG s = 0; s < TARGETS; s++)
        Source[s].Ready = Source[s].Visible = FALSE;
      RtlZeroMemory(Source, sizeof(Source));
      CHECK(StartAdapter() == STATUS_SUCCESS);
      AskChildren();
      Vsync(TRUE);
      break;
    }
    Play(Random(3) == 0 ? Random(3000) * MS : Random(200) * MS);
    CHECK(Child.Connected[0]);
  }
  for (ULONG n = 0; n < 2; n++) {
    Machine[n]->Fault(0, 0);
    Machine[n]->Silent(0);
  }
  Describe("storm, seed %u, is over", seed);
  Settle();
  End();
}

/* ---- a pipe that does not follow -------------------------------------------------------------------------------------------------------------- */

static VOID Silence(VOID) {
  static const ULONG both[TARGETS] = {0, 0, 0}, two[TARGETS] = {0, 1, 1},
                     none[TARGETS] = {0, 1, DEX_NO_SOURCE};

  Begin(8, 0);
  Settle();
  Describe("one of three is silent");
  CHECK(Show(both, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 20);
  Source[0].MaxGap = 0;
  Machine[0]->Silent(1);
  Play(4000 * MS);
  printf("longest wait for a picture: %llu us\n", Source[0].MaxGap);
  CHECK(Source[0].MaxGap < 400 * MS);
  Alive(300, 20);
  Machine[0]->Silent(0);
  Settle();

  Describe("a commit to a silent pipe");
  Machine[1]->Silent(1);
  {
    const ULONGLONG begin = K.Clock;

    CHECK(!NT_SUCCESS(Show(two, TRUE))); /* another mode */
    printf("commit gave up after %llu ms\n", (K.Clock - begin) / MS);
  }
  CHECK(Receipt(L"Wom1DisplayExtCommitMs") <= 2100 &&
        Receipt(L"Wom1DisplayExtCommitStatus") ==
            (ULONG)STATUS_GRAPHICS_VIDPN_MODALITY_NOT_SUPPORTED);
  CHECK(Shows[0] == 0 && Shows[1] == 1 && Shows[2] == 2); /* as before */
  for (ULONG n = 0; n < TARGETS; n++)
    Visibility(n, TRUE);
  Play(500 * MS);
  Source[0].MaxGap = 0;
  Play(500 * MS);
  CHECK(Source[0].MaxGap < 100 * MS); /* the panel and the other one go on */
  Play(4000 * MS);
  CHECK(Machine[0]->Showing());
  CHECK(Show(none, FALSE) == STATUS_SUCCESS); /* without the silent one */
  Play(1000 * MS);
  Alive(300, 20);
  Machine[1]->Silent(0);
  Settle();
  End();
}

/* The panel's own part of a commit or of a flip fails. */
static VOID PanelRefuses(VOID) {
  static const ULONG all[TARGETS] = {0, 1, 2}, one[TARGETS] = {1, 1, 1};

  Begin(9, 60);
  Settle();
  for (ULONG i = 0; i < 6; i++) {
    Describe("the panel refuses a commit, %u", i);
    S.FailCommit = 1;
    CHECK(!NT_SUCCESS(Show(i % 2 == 0 ? one : all, FALSE)));
    S.FailCommit = 0;
    for (ULONG n = 0; n < TARGETS; n++)
      if (Source[n].Ready)
        Visibility(n, TRUE);
    Play(1500 * MS);
    if (i % 2 == 0) {
      CHECK(Shows[1] == 1 && Shows[2] == 2);
      Alive(300, 20); /* the old picture is back everywhere */
    }
    CHECK(NT_SUCCESS(Show(i % 2 == 0 ? one : all, FALSE)));
    Play(1500 * MS);
    Alive(300, 20);
    if (i % 2 == 0) {
      S.Refuse = 7;
      Play(100 * MS);
      Alive(300, 20);
      CHECK(S.Refuse == 0);
    }
  }
  End();
}

static void *SecondProcessor(void *unused) {
  (void)Ddi.DxgkDdiInterruptRoutine(Panel, 0);
  Second = 4;
  return NULL;
}

/* The second line of the adapter interrupts while the first is looked at. */
static VOID TwoLines(VOID) {
  void *second;

  Begin(23, 0);
  Settle();
  for (ULONG i = 0; i < 4; i++) {
    const KIRQL old = K.Irql;
    ULONG before;

    Describe("two lines, round %u", i);
    Second = 1;
    CHECK(pthread_create(&second, NULL, SecondProcessor, NULL) == 0);
    while (Second == 1)
      usleep(100);
    before = RegisterReads[0];
    K.Irql = DEVICE_LEVEL;
    CHECK(Ddi.DxgkDdiInterruptRoutine(Panel, 1));
    K.Irql = old;
    CHECK(Second == 2 && RegisterReads[0] == before); /* one reader */
    CHECK(pthread_join(second, NULL) == 0 && Second == 4);
    CHECK(RegisterReads[0] != before);
    Second = 0;
    Play(300 * MS);
    Alive(300, 20);
  }
  End();
}

/* Not confirmed that it has stopped: off for good, the panel goes on. */
static VOID Dead(VOID) {
  static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE},
                     alone[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE};
  void *second;
  ULONG resets;

  Begin(10, 0);
  Settle();
  Describe("nothing is confirmed any more");
  CHECK(Show(both, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 20);
  Expired = TRUE; /* from now on it may read what is free */
  Machine[0]->Broken(1000, 1000000);
  Machine[0]->Silent(1);
  Source[0].MaxGap = 0;
  Play(5000 * MS);
  printf("pipe given up, longest wait: %llu us\n", Source[0].MaxGap);
  CHECK(Source[0].MaxGap < 1000 * MS);
  CHECK(Receipt(L"Wom1DisplayExtExpired") == 1);
  CHECK(!Child.Connected[1] && Child.Connected[0]);
  CHECK(Show(alone, FALSE) == STATUS_SUCCESS);
  Play(200 * MS);
  Alive(300, 40);
  /* No second try, also with a new cable. */
  Machine[0]->Broken(0, 0);
  Machine[0]->Silent(0);
  resets = Machine[0]->Resets();
  Cable(0, FALSE);
  CHECK(Port[0].Held == 0);
  Play(1500 * MS);
  MonitorsIn(1);
  CHECK(!Child.Connected[1] && Machine[0]->Resets() == resets);
  Cable(1, FALSE);
  Cable(0, FALSE);
  Play(1500 * MS);
  MonitorsIn(1);
  CHECK(Child.Connected[2]); /* the other pipe serves its port now */
  Machine[0]->Chatter();
  Play(100 * MS);
  /* Nor after a restart of the adapter; the other pipe works.  An interrupt
   * comes before the start and is still being looked at. */
  StopAdapter();
  CHECK(Receipt(L"Wom1DisplayExtDead") == 1);
  RtlZeroMemory(Source, sizeof(Source));
  Second = 1;
  CHECK(pthread_create(&second, NULL, SecondProcessor, NULL) == 0);
  while (Second == 1)
    usleep(100);
  CHECK(StartAdapter() == STATUS_SUCCESS);
  CHECK(pthread_join(second, NULL) == 0 && Second == 4);
  Second = 0;
  CHECK(Receipt(L"Wom1DisplayExtPipes") == 1 && Sources == 2);
  AskChildren();
  Vsync(TRUE);
  Play(5000 * MS);
  CHECK(Child.Connected[1] && Machine[0]->Resets() == resets);
  StopAdapter();
  Remove();
  CHECK(Contiguous != 0); /* what it may still read is kept */
}

/* ---- begin and end ------------------------------------------------------------------------------------------------------------------------------------ */

static VOID Power(DEVICE_POWER_STATE state, POWER_ACTION action) {
  NoRegistry = state != PowerDeviceD0;
  CHECK(Ddi.DxgkDdiSetPowerState(Panel, DISPLAY_ADAPTER_HW_ID, state, action) ==
        STATUS_SUCCESS);
  CHECK(PanelPower == (ULONG)state);
}
/* It cannot be stopped when the system shuts down. */
static VOID DeadAtPower(VOID) {
  static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE};
  ULONGLONG begin;

  Begin(21, 0);
  Settle();
  Describe("shutdown with a pipe that does not stop");
  CHECK(Show(both, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 20);
  Expired = TRUE;
  Machine[0]->Broken(1000, 1000000);
  begin = K.Clock;
  Power(PowerDeviceD3, PowerActionShutdown);
  CHECK(K.Clock - begin < 2100 * MS);
  CHECK(((const DEX_UNIT *)Attached[0])->Pipe.Dead && !Machine[1]->Running());
  Play(500 * MS);
}

static VOID Restarts(VOID) {
  static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE};

  Begin(11, 60);
  for (ULONG i = 0; i < 6; i++) {
    Describe("restart %u", i);
    Settle();
    Play(Random(500) * MS);
    StopAdapter();
    RtlZeroMemory(Source, sizeof(Source));
    if (i % 2 != 0)
      for (ULONG n = 0; n < 2; n++)
        Cable(n, FALSE);
    CHECK(StartAdapter() == STATUS_SUCCESS);
    CHECK(Sources == TARGETS);
    AskChildren();
    Vsync(TRUE);
    Play(Random(3) * 1000 * MS);
  }
  /* Windows never does it, but then nothing may run on into freed memory. */
  Describe("a start without the stop before it");
  Settle();
  Flipping = FALSE;
  CHECK(StartAdapter() == STATUS_SUCCESS);
  CHECK(Sources == TARGETS && K.Threads == PIPES);
  for (ULONG t = 0; t < TARGETS; t++)
    Shows[t] = DEX_NO_SOURCE;
  RtlZeroMemory(Source, sizeof(Source));
  AskChildren();
  Vsync(TRUE);
  Describe("a new start reports no sync before Windows asks for it");
  Settle();
  StopAdapter();
  RtlZeroMemory(Source, sizeof(Source));
  VsyncOn = FALSE;
  CHECK(StartAdapter() == STATUS_SUCCESS);
  AskChildren();
  MonitorsIn(1);
  CHECK(Show(both, FALSE) == STATUS_SUCCESS);
  Play(200 * MS); /* a report would be refused here */
  Vsync(TRUE);
  Play(500 * MS);
  Alive(300, 20);
  Settle();
  End();
}

static VOID DarkPath(VOID);
/* Every single request for memory, a view, a thread, a device may fail. */
static VOID Failures(VOID) {
  static const ULONG alone[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE};
  ULONG n, failed = 0;

  for (n = 1;; n++) {
    ULONG shows[TARGETS];

    Describe("allocation %u fails", n);
    NewWorld(12, 0);
    K.FailAt = n;
    CHECK(StartAdapter() == STATUS_SUCCESS);
    CHECK(Sources == Children && Sources >= 1);
    failed += Sources != TARGETS || Receipt(L"Wom1DisplayExtStart") != 0;
    AskChildren();
    Vsync(TRUE);
    MonitorsIn(3);
    CHECK(Child.Connected[0]);
    for (ULONG t = 0; t < TARGETS; t++)
      shows[t] = t < Sources && Child.Connected[t] ? t : DEX_NO_SOURCE;
    if (Sources == TARGETS) {
      CHECK(Show(shows, FALSE) == STATUS_SUCCESS);
    } else {
      OnlyPanel = TRUE;
      CHECK(Show(alone, FALSE) == STATUS_SUCCESS);
      OnlyPanel = FALSE;
    }
    Play(1500 * MS);
    Alive(300, 20);
    if (Sources == TARGETS && !Child.Connected[1]) {
      CHECK(Show(alone, FALSE) == STATUS_SUCCESS);
      DarkPath(); /* also if the pipe has no thread */
    }
    End();
    if (K.Allocations < n)
      break;
  }
  printf("%u requests, %u kept something from starting\n", n - 1, failed);
  CHECK(failed > 10);
}

/* The rows that Windows hands over are not what the table says. */
static VOID WrongRows(VOID) {
  static const ULONG alone[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE};

  for (ULONG i = 0; i < 23; i++) {
    ULONG pipes = 1; /* one is damaged, the other one works */
    ULONG hidden;

    Describe("wrong rows %u", i);
    RowsOfPipes = i == 0 ? 0 : i == 1 || i == 15 ? 1 : PIPES;
    NewWorld(13, 0);
    RowsOfPipes = PIPES;
    {
      CM_PARTIAL_RESOURCE_LIST *l = &Rows.L.List[0].PartialResourceList;
      CM_PARTIAL_RESOURCE_DESCRIPTOR *d = l->PartialDescriptors;

      if (i >= 2 && i < 7) { /* one row is missing */
        for (ULONG k = i - 1; k + 1 < l->Count; k++)
          d[k] = d[k + 1];
        l->Count--;
      } else if (i == 7) {
        d[2].u.Memory.Length = 0x8000;
      } else if (i == 8) {
        d[2].u.Memory.Start.QuadPart += 0x1000;
        d[2].u.Memory.Length = 0x1000;
      } else if (i == 9) {
        d[4].Flags = CM_RESOURCE_INTERRUPT_LATCHED;
      } else if (i == 10) {
        d[2] = d[1]; /* twice */
      } else if (i == 11) {
        ViewPhysical += 0x4000;
      } else if (i == 12) {
        T.H.Checksum++; /* only read at DriverEntry: no change */
      } else if (i == 13) { /* all are there, and one twice */
        for (ULONG k = l->Count++; k > 2; k--)
          d[k] = d[k - 1];
      } else if (i == 14 || i == 15) {
        d[2].u.Memory.Start.QuadPart += 0x1000;
      }
      hidden = l->Count - 1;
    }
    /* What the table gives to the pipe is memory that Windows uses: nothing but
     * this driver would keep the pipe away from it. */
    if (i >= 16) {
      PHYSICAL_MEMORY_RANGE *m = &WindowsMemory[2];
      const DCP_TABLE_PIPE *p = &T.P[0];

      m->NumberOfBytes.QuadPart = 0x1000;
      if (i == 16) /* the last page of a piece of its image */
        m->BaseAddress.QuadPart =
            (LONGLONG)(p->Segments[1].Physical + p->Segments[1].Size - 0x1000);
      else if (i == 17) /* the page behind it is no harm */
        m->BaseAddress.QuadPart =
            (LONGLONG)(p->Segments[1].Physical + p->Segments[1].Size);
      else if (i == 18)
        m->BaseAddress.QuadPart = (LONGLONG)p->TableStart;
      else if (i == 19)
        m->BaseAddress.QuadPart = (LONGLONG)p->Registers[3].Base;
      else if (i == 20)
        m->BaseAddress.QuadPart = (LONGLONG)p->Block[DcpBlockCpu].Base;
      else if (i == 21) /* the table does not say where this one lies */
        m->BaseAddress.QuadPart = SEGMENT_GUEST - 0x1000;
      else
        NoMemoryList = TRUE;
    }
    if (i == 0 || i == 11 || i == 15 || i == 21 || i == 22)
      pipes = 0;
    else if (i == 17)
      pipes = 2;
    else if (i == 12)
      pipes = 2;
    CHECK(StartAdapter() == STATUS_SUCCESS);
    CHECK(Sources == 1 + pipes && Children == 1 + pipes);
    CHECK(Receipt(L"Wom1DisplayExtHidden") == hidden);
    if (i >= 16 && i != 17)
      CHECK(Receipt(L"Wom1DisplayExtStart") ==
            (ULONG)STATUS_CONFLICTING_ADDRESSES);
    AskChildren();
    Vsync(TRUE);
    OnlyPanel = TRUE;
    CHECK(Show(alone, FALSE) == STATUS_SUCCESS);
    OnlyPanel = FALSE;
    Play(200 * MS);
    Alive(200, 50);
    End();
  }
}

/* Receipts of an earlier start of Windows are not taken for new ones. */
static VOID OldReceipts(VOID) {
  static const WCHAR *const old[] = {
      L"Wom1DisplayExtTable",  L"Wom1DisplayExtDead",
      L"Wom1DisplayExtUnload", L"Wom1DisplayExtExpired",
      L"Wom1DisplayExtPort",   L"Wom1DisplayExtCommitStatus"};

  Describe("old receipts");
  RtlZeroMemory(Receipts, sizeof(Receipts));
  for (ULONG i = 0; i < 6; i++)
    AdmissionRecordService(NULL, old[i], 4711);
  AdmissionRecordService(NULL, L"Wom1Other", 4711); /* not ours */
  KeepReceipts = TRUE;
  Begin(14, 0);
  KeepReceipts = FALSE;
  for (ULONG i = 0; i < 6; i++)
    CHECK(Receipt(old[i]) != 4711);
  CHECK(Receipt(L"Wom1Other") == 4711);
  End();
}

/* ---- single questions -------------------------------------------------------------------------------------------------------------------------------- */

static struct {
  D3DKMDT_MONITOR_SOURCE_MODE Mode;
  ULONG Made, Added, Released, Preferred, Fail, Calls;
} MonitorSet;
static NTSTATUS APIENTRY WNewMonitorMode(CONST D3DKMDT_HMONITORSOURCEMODESET Set,
                                         D3DKMDT_MONITOR_SOURCE_MODE **Mode) {
  if (++MonitorSet.Calls == MonitorSet.Fail)
    return STATUS_NO_MEMORY;
  MonitorSet.Made++;
  RtlZeroMemory(&MonitorSet.Mode, sizeof(MonitorSet.Mode));
  *Mode = &MonitorSet.Mode;
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WAddMonitorMode(CONST D3DKMDT_HMONITORSOURCEMODESET Set,
                                         D3DKMDT_MONITOR_SOURCE_MODE *Mode) {
  if (++MonitorSet.Calls == MonitorSet.Fail)
    return MonitorSet.Fail % 4 == 0 ? STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET
                                    : STATUS_NO_MEMORY;
  CHECK(Mode->VideoSignalInfo.ActiveSize.cx != 0 &&
        Mode->VideoSignalInfo.TotalSize.cx > Mode->VideoSignalInfo.ActiveSize.cx &&
        Mode->VideoSignalInfo.PixelRate != 0 && Mode->Origin == D3DKMDT_MCO_DRIVER);
  MonitorSet.Preferred += Mode->Preference == D3DKMDT_MP_PREFERRED;
  MonitorSet.Added++;
  return STATUS_SUCCESS;
}
static NTSTATUS APIENTRY WReleaseMonitorMode(
    CONST D3DKMDT_HMONITORSOURCEMODESET Set,
    CONST D3DKMDT_MONITOR_SOURCE_MODE *Mode) {
  MonitorSet.Released++;
  return STATUS_SUCCESS;
}
static VOID MonitorModes(ULONG t) {
  DXGK_MONITORSOURCEMODESET_INTERFACE set;
  DXGKARG_RECOMMENDMONITORMODES a;
  ULONG calls;

  RtlZeroMemory(&set, sizeof(set));
  set.pfnCreateNewModeInfo = WNewMonitorMode;
  set.pfnAddMode = WAddMonitorMode;
  set.pfnReleaseModeInfo = WReleaseMonitorMode;
  a.VideoPresentTargetId = t;
  a.hMonitorSourceModeSet = (D3DKMDT_HMONITORSOURCEMODESET)5;
  a.pMonitorSourceModeSetInterface = &set;
  RtlZeroMemory(&MonitorSet, sizeof(MonitorSet));
  CHECK(Ddi.DxgkDdiRecommendMonitorModes(Panel, &a) == STATUS_SUCCESS);
  CHECK(MonitorSet.Added == MonitorSet.Made && MonitorSet.Made > 3 &&
        MonitorSet.Preferred == 1);
  calls = MonitorSet.Calls;
  for (ULONG n = 1; n <= calls; n++) {
    NTSTATUS status;

    RtlZeroMemory(&MonitorSet, sizeof(MonitorSet));
    MonitorSet.Fail = n;
    status = Ddi.DxgkDdiRecommendMonitorModes(Panel, &a);
    CHECK(MonitorSet.Made == MonitorSet.Added + MonitorSet.Released);
    CHECK(NT_SUCCESS(status) == (n % 4 == 0));
  }
}

static NTSTATUS TryFlip(ULONG n, ULONG wrong) {
  static BUFFER b;
  DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 a;
  DXGK_MULTIPLANE_OVERLAY_PLANE3 plane, *planes[2] = {&plane, &plane};
  DXGK_PRIMARYCONTEXTDATA primary, *primaries[1] = {&primary};

  b = Source[n].Buffer[0];
  RtlZeroMemory(&a, sizeof(a));
  RtlZeroMemory(&plane, sizeof(plane));
  RtlZeroMemory(&primary, sizeof(primary));
  a.VidPnSourceId = n;
  a.PlaneCount = 1;
  a.ppPlanes = planes;
  plane.PresentId = ++PresentIds;
  plane.InputFlags.Enabled = 1;
  plane.InputFlags.FlipOnNextVSync = 1;
  plane.ContextCount = 1;
  plane.ppContextData = primaries;
  primary.hAllocation = &b.Handle;
  primary.SegmentId = 2;
  primary.SegmentAddress.QuadPart = (LONGLONG)b.Address;
  switch (wrong) {
  case 1:
    primary.SegmentAddress.QuadPart = (LONGLONG)(SEGMENT_BASE - 0x10000);
    break;
  case 2: /* its end lies outside */
    primary.SegmentAddress.QuadPart = (LONGLONG)(SEGMENT_BASE + SEGMENT_SIZE - 0x10000);
    break;
  case 3:
    primary.SegmentAddress.QuadPart += 4;
    break;
  case 4:
    primary.SegmentId = 1;
    break;
  case 5:
    b.Handle.Object.Magic++;
    break;
  case 6:
    b.Handle.Object.Description.Height--;
    break;
  case 7:
    b.Handle.Object.Description.Pitch = b.Handle.Object.Description.Width * 4 - 64;
    break;
  case 8:
    b.Handle.Object.Description.Format = D3DDDIFMT_R5G6B5;
    break;
  case 9:
    primary.hAllocation = NULL;
    break;
  case 10:
    a.PlaneCount = 2;
    break;
  case 11:
    plane.LayerIndex = 1;
    break;
  case 12:
    plane.ContextCount = 0;
    break;
  case 13:
    a.VidPnSourceId = TARGETS;
    break;
  case 14:
    primary.SegmentAddress.QuadPart = 0;
    break;
  case 15:
    b.Handle.Object.Description.BytesPerPixel = 8;
    break;
  case 16:
    a.ppPlanes = NULL;
    break;
  case 17:
    b.Handle.Object.Description.Pitch += 4;
    break;
  case 18: /* a native resource whose description says something else */
    b.Handle.ScanoutCapable = 0;
    break;
  }
  return Ddi.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(Panel, &a);
}

typedef struct CHECK3 {
  DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 Plane[4], *List[4];
  DXGKARG_CHECKMULTIPLANEOVERLAYSUPPORT3 A;
} CHECK3;
static VOID Planes(CHECK3 *c, ULONG count, const ULONG *sources) {
  RtlZeroMemory(c, sizeof(*c));
  c->A.PlaneCount = count;
  c->A.ppPlanes = c->List;
  for (ULONG i = 0; i < count; i++) {
    DXGK_MULTIPLANE_OVERLAY_PLANE_WITH_SOURCE2 *p = &c->Plane[i];
    const SOURCE *s = &Source[sources[i]];

    c->List[i] = p;
    p->hAllocation = (HANDLE)&s->Buffer[0].Handle;
    p->VidPnSourceId = sources[i];
    p->PlaneAttributes.SrcRect.right = s->Width;
    p->PlaneAttributes.SrcRect.bottom = s->Height;
    p->PlaneAttributes.DstRect = p->PlaneAttributes.ClipRect =
        p->PlaneAttributes.SrcRect;
    p->PlaneAttributes.Rotation = D3DDDI_ROTATION_IDENTITY;
    p->PlaneAttributes.ColorSpaceType = D3DDDI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
  }
}
static BOOLEAN PlanesOk(CHECK3 *c) {
  ULONG sources[4];

  for (ULONG i = 0; i < c->A.PlaneCount; i++)
    sources[i] = c->Plane[i].VidPnSourceId;
  c->A.Supported = 7;
  CHECK(Ddi.DxgkDdiCheckMultiPlaneOverlaySupport3(Panel, &c->A) == STATUS_SUCCESS);
  CHECK(c->A.Supported != 7);
  for (ULONG i = 0; i < c->A.PlaneCount; i++)
    CHECK(c->Plane[i].VidPnSourceId == sources[i]); /* given back unchanged */
  return c->A.Supported != 0;
}

static VOID Questions(VOID) {
  static const ULONG routes[][TARGETS] = {
      {0, 1, 2}, {1, 0, 0}, {0, 0, 1}, {DEX_NO_SOURCE, 0, 1}, {2, 2, 0}};
  static const ULONG both[2] = {0, 1};

  Begin(14, 0);
  Settle();
  for (ULONG r = 0; r < RTL_NUMBER_OF(routes); r++) {
    CHECK(Show(routes[r], FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    for (ULONG n = 0; n < TARGETS; n++) {
      DXGKARG_GETMULTIPLANEOVERLAYCAPS caps;
      const BOOLEAN monitor = Shows[1] == n || Shows[2] == n;
      ULONG two[2] = {n, n};
      CHECK3 c;

      Describe("questions, route %u, source %u", r, n);
      RtlZeroMemory(&caps, sizeof(caps));
      caps.VidPnSourceId = n;
      CHECK(Ddi.DxgkDdiGetMultiPlaneOverlayCaps(Panel, &caps) == STATUS_SUCCESS);
      CHECK(caps.VidPnSourceId == n && caps.MaxPlanes == 1 &&
            caps.MaxYUVPlanes == 0 && caps.MaxStretchFactor == 1.0f &&
            caps.MaxShrinkFactor == 1.0f);
      if (Screens(n) == 0)
        continue;
      Planes(&c, 1, two);
      CHECK(PlanesOk(&c));
      Planes(&c, 2, two);
      CHECK(!PlanesOk(&c));
      for (ULONG k = 0; monitor && k < 9; k++) {
        ADMISSION_ALLOCATION_HANDLE h;
        DXGK_MULTIPLANE_OVERLAY_ATTRIBUTES3 *p = &c.Plane[0].PlaneAttributes;

        Planes(&c, 1, two);
        h = Source[n].Buffer[0].Handle;
        c.Plane[0].hAllocation = &h;
        CHECK(PlanesOk(&c));
        if (k == 0)
          p->SrcRect.right--;
        else if (k == 1)
          p->DstRect.top++;
        else if (k == 2)
          p->ClipRect.bottom--;
        else if (k == 3)
          p->Rotation = D3DDDI_ROTATION_90;
        else if (k == 4)
          p->Blend.AlphaBlend = 1;
        else if (k == 5)
          p->ColorSpaceType = D3DDDI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
        else if (k == 6)
          h.ScanoutCapable = 0;
        else if (k == 7)
          h.Object.Description.Width--;
        else
          c.Plane[0].LayerIndex = 1;
        CHECK(!PlanesOk(&c) && c.A.ReturnInfo.FailingPlane == 0);
      }
      for (ULONG k = 1; monitor && k <= 18; k++)
        CHECK(TryFlip(n, k) == STATUS_INVALID_PARAMETER);
      /* A small full-screen program and a pointer. */
      {
        DXGKARG_SETPOINTERPOSITION position;
        DXGKARG_SETPOINTERSHAPE shape;

        RtlZeroMemory(&position, sizeof(position));
        RtlZeroMemory(&shape, sizeof(shape));
        position.VidPnSourceId = shape.VidPnSourceId = n;
        CHECK(Ddi.DxgkDdiSetPointerPosition(Panel, &position) == STATUS_SUCCESS);
        CHECK(Ddi.DxgkDdiSetPointerShape(Panel, &shape) == STATUS_NOT_SUPPORTED);
        position.VidPnSourceId = shape.VidPnSourceId = TARGETS;
        CHECK(Ddi.DxgkDdiSetPointerPosition(Panel, &position) ==
              STATUS_INVALID_PARAMETER);
        CHECK(Ddi.DxgkDdiSetPointerShape(Panel, &shape) ==
              STATUS_INVALID_PARAMETER);
      }
      /* The surface that Windows itself shows. */
      for (ULONG k = 0; k < 4; k++) {
        D3DKMDT_SHAREDPRIMARYSURFACEDATA primary;
        DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA a;
        ADMISSION_ALLOCATION_DESCRIPTION is;
        NTSTATUS status;

        RtlZeroMemory(&primary, sizeof(primary));
        RtlZeroMemory(&a, sizeof(a));
        primary.Width = k == 1 ? 40000 : Source[n].Width;
        primary.Height = Source[n].Height;
        primary.Format = k == 2 ? D3DDDIFMT_R5G6B5 : Source[n].Format;
        primary.VidPnSourceId = k == 3 ? TARGETS : n;
        a.StandardAllocationType = D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE;
        a.pCreateSharedPrimarySurfaceData = &primary;
        a.pAllocationPrivateDriverData = &is;
        a.AllocationPrivateDriverDataSize = sizeof(is);
        status = Ddi.DxgkDdiGetStandardAllocationDriverData(Panel, &a);
        CHECK(primary.VidPnSourceId == (k == 3 ? TARGETS : n));
        CHECK(k == 2 || NT_SUCCESS(status) == (k == 0));
        if (k == 0)
          CHECK(a.AllocationPrivateDriverDataSize == sizeof(is));
      }
    }
    /* Two screens with their own pictures, asked at once. */
    if (Screens(0) != 0 && Screens(1) != 0) {
      CHECK3 c;

      Planes(&c, 2, both);
      CHECK(PlanesOk(&c));
      c.Plane[Shows[1] == 1 || Shows[2] == 1].PlaneAttributes.DstRect.right++;
      CHECK(!PlanesOk(&c));
      CHECK(c.A.ReturnInfo.FailingPlane == (Shows[1] == 1 || Shows[2] == 1));
    }
    for (ULONG t = 1; t < TARGETS; t++) {
      DXGKARG_GETSCANLINE line;
      ULONG blank = 0, highest = 0;
      const ULONG lines = PathTo(TheVidPn, t) == NULL ? 0 :
          TheVidPn->Target[t]->Mode[TheVidPn->Target[t]->Pinned - 1]
              .VideoSignalInfo.ActiveSize.cy;

      if (Shows[t] == DEX_NO_SOURCE)
        continue;
      Flipping = FALSE; /* a still picture; the model shows new ones early */
      Play(100 * MS);
      for (ULONG i = 0; i < 400; i++) {
        RtlZeroMemory(&line, sizeof(line));
        line.VidPnTargetId = t;
        CHECK(Ddi.DxgkDdiGetScanLine(Panel, &line) == STATUS_SUCCESS);
        CHECK(line.ScanLine < lines);
        blank += line.InVerticalBlank;
        if (line.ScanLine > highest)
          highest = line.ScanLine;
        Play(131);
      }
      CHECK(blank != 0 && blank < 60 && highest > lines * 9 / 10);
      Flipping = TRUE;
      {
        DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH a;
        D3DKMDT_VIDPN_PRESENT_PATH *p = &a.VidPnPresentPathInfo;

        for (ULONG k = 0; k < 6; k++) {
          *p = *PathTo(TheVidPn, t);
          p->GammaRamp.Type = D3DDDI_GAMMARAMP_DEFAULT;
          if (k == 1)
            p->ContentTransformation.Rotation = D3DKMDT_VPPR_ROTATE180;
          else if (k == 2)
            p->ContentTransformation.Scaling = D3DKMDT_VPPS_CUSTOM;
          else if (k == 3)
            p->GammaRamp.Type = D3DDDI_GAMMARAMP_RGB256x3x16;
          else if (k == 4)
            p->VidPnSourceId = (p->VidPnSourceId + 1) % TARGETS;
          else if (k == 5)
            p->VidPnTargetId = TARGETS;
          CHECK(NT_SUCCESS(Ddi.DxgkDdiUpdateActiveVidPnPresentPath(Panel, &a)) ==
                (k == 0));
        }
      }
    }
    Play(300 * MS);
    Alive(300, 20); /* nothing of all that has disturbed a picture */
  }
  MonitorModes(1);
  MonitorModes(2);
  for (ULONG t = 1; t <= TARGETS; t++) {
    DXGKARG_UPDATEMONITORLINKINFO link;

    RtlFillMemory(&link, sizeof(link), 0xff);
    link.VideoPresentTargetId = t;
    CHECK(NT_SUCCESS(Ddi.DxgkDdiUpdateMonitorLinkInfo(Panel, &link)) ==
          (t < TARGETS));
    CHECK(t == TARGETS || (link.MonitorLinkInfo.Capabilities.Value == 0 &&
                           link.MonitorLinkInfo.DitheringSupport.Value == 0));
  }
  {
    DXGKARG_SETVIDPNSOURCEVISIBILITY a = {TARGETS, TRUE};

    CHECK(Ddi.DxgkDdiSetVidPnSourceVisibility(Panel, &a) ==
          STATUS_INVALID_PARAMETER);
  }
  /* A hidden source is black on its monitor, and comes back. */
  Describe("a monitor goes dark");
  Settle();
  Visibility(1, FALSE);
  Play(100 * MS);
  CHECK(!Machine[0]->Showing() && Machine[1]->Showing());
  Visibility(1, TRUE);
  Play(100 * MS);
  CHECK(Machine[0]->Showing());
  CHECK(CommitOne(TheVidPn, 1, TRUE) == STATUS_SUCCESS); /* its power off */
  Play(200 * MS);
  CHECK(!Machine[0]->Showing() && Machine[1]->Showing());
  CHECK(CommitOne(TheVidPn, 1, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 20);
  /* The boot display goes to somebody else. */
  {
    DXGK_DISPLAY_INFORMATION info;

    Flipping = FALSE;
    (void)Ddi.DxgkDdiStopDeviceAndReleasePostDisplayOwnership(Panel, 0, &info);
    for (ULONG p = 0; p < PIPES; p++) {
      ULONGLONG found[MACHINE_READS];

      CHECK(Machine[p]->Reads(found) == 0);
    }
  }
  End();
}

/* ---- single safeguards --------------------------------------------------------------------------------------------------------------------- */

/* A path to a target without a monitor: Windows' idea of it may be old. */
static VOID Force(VIDPN *v, ULONG t) {
  const ULONG n = PathTo(v, t)->VidPnSourceId;
  D3DKMDT_VIDPN_SOURCE_MODE *m = &v->Source[n]->Mode[0];
  D3DKMDT_VIDPN_TARGET_MODE *g = &v->Target[t]->Mode[0];
  D3DKMDT_2DREGION size = {1920, 1080}, total = {2200, 1125};

  m->Type = D3DKMDT_RMT_GRAPHICS;
  m->Format.Graphics.PrimSurfSize = m->Format.Graphics.VisibleRegionSize = size;
  m->Format.Graphics.Stride = 1920 * 4;
  m->Format.Graphics.PixelFormat = D3DDDIFMT_A8R8G8B8;
  m->Format.Graphics.PixelValueAccessMode = D3DKMDT_PVAM_DIRECT;
  g->VideoSignalInfo.ActiveSize = size;
  g->VideoSignalInfo.TotalSize = total;
  g->VideoSignalInfo.VSyncFreq.Numerator = 60;
  g->VideoSignalInfo.VSyncFreq.Denominator = 1;
  v->Source[n]->Count = v->Source[n]->Pinned = 1;
  v->Target[t]->Count = v->Target[t]->Pinned = 1;
  PathTo(v, t)->ContentTransformation.Scaling = D3DKMDT_VPPS_IDENTITY;
  PathTo(v, t)->ContentTransformation.Rotation = D3DKMDT_VPPR_IDENTITY;
}
static NTSTATUS CommitRaw(VIDPN *v, ULONG affected, BOOLEAN enforce) {
  DXGKARG_COMMITVIDPN a;

  RtlZeroMemory(&a, sizeof(a));
  a.hFunctionalVidPn = (D3DKMDT_HVIDPN)v;
  a.AffectedVidPnSourceId = affected;
  a.MonitorConnectivityChecks = enforce ? D3DKMDT_MCC_ENFORCE : D3DKMDT_MCC_IGNORE;
  return Ddi.DxgkDdiCommitVidPn(Panel, &a);
}
static VOID Replace(VIDPN *v) {
  if (TheVidPn != NULL)
    FreeVidPn(TheVidPn);
  TheVidPn = v;
}
/* The panel stays as it is; target 1 gets source 1.  Flips go on for both. */
static VOID DarkPath(VOID) {
  static const ULONG shows[TARGETS] = {0, 1, DEX_NO_SOURCE};
  VIDPN *v = NewVidPn(shows);
  const ULONGLONG begin = K.Clock;

  CHECK(Shows[0] == 0 && !Child.Connected[1]);
  *v->Source[0] = *TheVidPn->Source[0];
  *v->Target[0] = *TheVidPn->Target[0];
  *PathTo(v, 0) = *PathTo(TheVidPn, 0);
  Force(v, 1);
  CHECK(!Supported(v));
  CHECK(CommitRaw(v, D3DDDI_ID_ALL, TRUE) ==
        STATUS_GRAPHICS_INVALID_VIDPN_TOPOLOGY);
  CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  CHECK(K.Clock - begin < 100 * MS); /* there is nothing to wait for */
  Replace(v);
  MakeBuffers(1, 1920, 1080, D3DDDIFMT_A8R8G8B8);
  CHECK(Flip(1) == STATUS_SUCCESS);
  Visibility(1, TRUE);
  Play(300 * MS);
  Alive(500, 30);
}
/* The registry says how far a pipe has come: after a check without a picture
 * nothing else is left to ask. */
static VOID Stages(VOID) {
  const DEX_UNIT_RECEIPT *r = &PipeReceipt[0];
  ULONG written;

  Describe("stages");
  RtlZeroMemory(PipeReceipt, sizeof(PipeReceipt));
  Begin(25, 0);
  Play(500 * MS);
  /* Without a port: it was stopped and is proved to be ours, no more. */
  for (ULONG p = 0; p < PIPES; p++)
    CHECK(PipeReceipt[p].Version == 1 && PipeReceipt[p].Pipe == T.P[p].Pipe &&
          PipeReceipt[p].Stage == DexStageNone && !PipeReceipt[p].Dead &&
          PipeReceipt[p].ResetStep == DcpResetDone &&
          PipeReceipt[p].ResetAnswer == 1);
  CHECK(!Machine[0]->Running() && !Machine[1]->Running());
  Settle();
  CHECK(r->Stage == DexStageOpen && r->Highest == DexStageOpen);
  CHECK(r->Modes != 0 && r->EdidBytes >= 128 && r->ReadOnly == 1);
  CHECK(r->Failures == 0 && r->Restarts == 0 && r->NoPlanes == 0);
  /* Written on a change, not with every picture. */
  written = PipeReceipts;
  Alive(1000, 20);
  CHECK(PipeReceipts == written);
  for (ULONG n = 0; n < 2; n++)
    if (Port[n].Pipe == 1)
      Cable(n, FALSE);
  Play(1500 * MS);
  CHECK(r->Stage < DexStagePresent && r->Highest == DexStageOpen);
  End();
  CHECK(r->Highest == DexStageOpen);
  /* Also what the end was like. */
  Begin(27, 0);
  Settle();
  CHECK(r->Stage == DexStageOpen);
  End();
  CHECK(r->Stage == DexStageNone && r->Highest == DexStageOpen && !r->Dead &&
        r->ResetStep == DcpResetDone);
  /* It cannot be stopped, and no port was ever there. */
  NewWorld(26, 0);
  Expired = TRUE;
  Machine[0]->Broken(1000, 1000000);
  CHECK(StartAdapter() == STATUS_SUCCESS);
  AskChildren();
  Vsync(TRUE);
  Play(3000 * MS);
  CHECK(r->Dead == 1 && r->Stage == DexStageNone && r->Highest == DexStageNone);
  CHECK(r->ResetStep == DcpResetPulse || r->ResetStep == DcpResetStopped);
  CHECK(PipeReceipt[1].Dead == 0 && PipeReceipt[1].ResetStep == DcpResetDone);
  Machine[0]->Broken(0, 0);
  StopAdapter();
  Remove();
}

/* A flip that needs no GPU: the source allocation is judged by its screen. */
static ULONG PanelPresents;
NTSTATUS AdmissionDdiPresent(HANDLE Context, DXGKARG_PRESENT *Args) {
  PanelPresents++;
  return STATUS_INVALID_PARAMETER;
}
static VOID Presents(VOID) {
  static const ULONG shows[TARGETS] = {0, 1, 1};
  static DXGK_PRESENTALLOCATIONINFO list[3];
  ADMISSION_RENDER_CONTEXT *context = calloc(1, sizeof(*context));
  ADMISSION_DEVICE device;
  ADMISSION_OPEN_ALLOCATION opened;
  ADMISSION_ALLOCATION_HANDLE handle;
  DXGKARG_PRESENT a;
  UINT width, height;

  Begin(27, 0);
  Settle();
  Want = (DEX_SIZE){1920, 1080};
  CHECK(Show(shows, FALSE) == STATUS_SUCCESS);
  Want = (DEX_SIZE){0, 0};
  Play(1500 * MS);
  width = Panel->CommittedWidth;
  height = Panel->CommittedHeight;
  for (ULONG k = 0; k < 14; k++) {
    const ULONG before = PanelPresents;

    Describe("present, case %u", k);
    Panel->CommittedWidth = 2560; /* another size than the monitors */
    Panel->CommittedHeight = 1600;
    RtlZeroMemory(&device, sizeof(device));
    RtlZeroMemory(&opened, sizeof(opened));
    RtlZeroMemory(&a, sizeof(a));
    RtlZeroMemory(list, sizeof(list));
    RtlZeroMemory(context, sizeof(*context));
    Panel->ObjectAdapter.Magic = ADMISSION_OBJECT_ADAPTER_MAGIC;
    device.Object.Magic = ADMISSION_OBJECT_DEVICE_MAGIC;
    device.Object.Adapter = &Panel->ObjectAdapter;
    context->Object.Magic = ADMISSION_OBJECT_CONTEXT_MAGIC;
    context->Object.Device = &device.Object;
    handle = Source[1].Buffer[0].Handle;
    opened.Magic = ADMISSION_OPEN_ALLOCATION_MAGIC;
    opened.Device = &device;
    opened.Allocation = &handle.Object;
    list[DXGK_PRESENT_SOURCE_INDEX].hDeviceSpecificAllocation = &opened;
    a.pAllocationInfo = list;
    a.NumSrcAllocations = 1;
    a.Flags.Value = 4;
    switch (k) {
    case 1:
      a.Flags.Value = 4 | 8;
      break;
    case 2: /* a copy */
      a.Flags.Value = 1;
      break;
    case 3:
      handle.ScanoutCapable = 0;
      break;
    case 4:
      handle.Object.Description.Width--;
      break;
    case 5:
      a.pDmaBuffer = list;
      break;
    case 6:
      a.NumDstAllocations = 1;
      break;
    case 7:
      opened.Magic++;
      break;
    case 8:
      opened.Device = NULL;
      break;
    case 9:
      handle.Object.Magic++;
      break;
    case 10: /* the panel's own size */
      Panel->CommittedWidth = handle.Object.Description.Width;
      Panel->CommittedHeight = handle.Object.Description.Height;
      break;
    case 11:
      device.Object.Magic++;
      break;
    case 12:
      a.pAllocationInfo = NULL;
      break;
    case 13:
      Panel->ObjectAdapter.Magic++;
      break;
    }
    CHECK(Ddi.DxgkDdiPresent(context, &a) ==
          (k < 2 ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER));
    CHECK(PanelPresents == before + (k < 2 ? 0u : 1u));
    if (k == 0) /* also with the device's handle */
      CHECK(Ddi.DxgkDdiPresent(&device, &a) == STATUS_SUCCESS);
  }
  Panel->CommittedWidth = width;
  Panel->CommittedHeight = height;
  CHECK(Ddi.DxgkDdiPresent(NULL, &a) == STATUS_INVALID_PARAMETER);
  CHECK(Ddi.DxgkDdiPresent(context, NULL) == STATUS_INVALID_PARAMETER);
  free(context);
  End();
}

static VOID NoMonitor(VOID) {
  static const ULONG alone[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE},
                     two[TARGETS] = {0, 1, DEX_NO_SOURCE};

  Begin(15, 40);
  CHECK(Show(alone, FALSE) == STATUS_SUCCESS);
  DarkPath();
  Describe("the monitor of a path is pulled");
  MonitorsIn(1);
  CHECK(Show(two, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 40);
  Cable(0, FALSE);
  Play(1500 * MS);
  CHECK(!Child.Connected[1]);
  Alive(500, 30); /* Windows has not taken the path away */
  /* A flip that failed is not the last picture of anybody. */
  Describe("a flip fails, then the monitor goes");
  Settle();
  Flipping = FALSE;
  Play(100 * MS);
  {
    static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE},
                       away[TARGETS] = {1, 0, DEX_NO_SOURCE};
    VIDPN *back = NewVidPn(both), *v = NewVidPn(away);
    ULONG resets;

    Want = (DEX_SIZE){1920, 1080};
    PinAll(back, FALSE);
    PinAll(v, FALSE);
    CHECK(Show(both, FALSE) == STATUS_SUCCESS);
    Want = (DEX_SIZE){0, 0};
    Play(1500 * MS);
    Flipping = FALSE;
    Play(100 * MS);
    resets = Machine[0]->Resets();
    S.Refuse = 1;
    CHECK(!NT_SUCCESS(Flip(0)));
    Play(500 * MS);
    CHECK(Machine[0]->Resets() == resets && Machine[0]->Showing());
    /* The panel goes and comes; nobody waits for the monitor then. */
    CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    CHECK(CommitOne(back, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    Flipping = FALSE;
    FreeVidPn(v);
    Replace(back);
    Play(500 * MS);
    CHECK(Machine[0]->Resets() == resets && Machine[0]->Showing());
    Cable(0, FALSE);
    Play(500 * MS);
    Flipping = TRUE;
    Alive(500, 30);
  }
  End();
}

/* The panel gets another source while nothing is hidden before. */
static VOID Moves(VOID) {
  static const ULONG a[TARGETS] = {0, 1, 2}, b[TARGETS] = {1, 0, 2},
                     c[TARGETS] = {DEX_NO_SOURCE, 0, 1},
                     d[TARGETS] = {DEX_NO_SOURCE, 1, 2};

  Begin(16, 0);
  MonitorsIn(3);
  Want = (DEX_SIZE){1920, 1080};
  KeepOn = TRUE;
  CHECK(Show(a, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  for (ULONG i = 0; i < 32; i++) {
    const ULONG *next = i % 4 == 0   ? b
                        : i % 4 == 1 ? c
                        : i % 4 == 2 ? d
                                     : a;

    Describe("move %u", i);
    if (i % 4 == 0) { /* fails first: the old picture is back */
      S.FailCommit = 1;
      CHECK(!NT_SUCCESS(Show(next, FALSE)));
      /* One commit for each source may have taken it from the panel first. */
      CHECK(S.Visible == (Shows[0] != DEX_NO_SOURCE));
      Play(300 * MS);
      Alive(200, 30);
    }
    CHECK(Show(next, FALSE) == STATUS_SUCCESS);
    if (next == c || next == d) {
      Visibility(D3DDDI_ID_ALL, TRUE);
      Visibility(0, TRUE);
      CHECK(!S.Visible);
    }
    Play(Random(40) * MS);
    Alive(300, 20);
  }
  /* The old source goes on elsewhere, and the new one has no flip yet: the
   * panel must not go on reading the old one's last picture. */
  for (ULONG i = 0; i < 4; i++) {
    VIDPN *v = NewVidPn(b);

    Describe("moved without a flip %u", i);
    PinAll(v, FALSE);
    CHECK(Show(a, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Flipping = FALSE;
    Play(100 * MS);
    CHECK(S.Visible);
    CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    Flipping = FALSE;
    Replace(v);
    for (ULONG n = 0; n < 2 * BUFFERS; n++) {
      Play(500 * MS);
      CHECK(Flip(0) == STATUS_SUCCESS);
    }
    Play(100 * MS);
    CHECK(Source[0].Complete == Source[0].Newest);
    Flipping = TRUE;
    Alive(500, 20);
  }
  /* Flips that are under way when a second screen joins the source. */
  for (ULONG i = 0; i < 40; i++) {
    static const ULONG apart[TARGETS] = {0, 1, DEX_NO_SOURCE},
                       second[TARGETS] = {DEX_NO_SOURCE, 0, DEX_NO_SOURCE},
                       joined[TARGETS] = {0, 0, DEX_NO_SOURCE};
    VIDPN *v = NewVidPn(joined);

    Describe("join %u", i);
    PinAll(v, FALSE);
    CHECK(Show(i % 2 == 0 ? apart : second, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Flipping = FALSE;
    Play(100 * MS + Random(17000));
    CHECK(Source[0].Complete == Source[0].Newest);
    CHECK(Flip(0) == STATUS_SUCCESS);
    CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    Flipping = FALSE;
    Replace(v);
    Visibility(0, TRUE);
    Play(300 * MS);
    CHECK(Source[0].Complete == Source[0].Newest); /* without another flip */
    Flipping = TRUE;
    Alive(300, 20);
  }
  Want = (DEX_SIZE){0, 0};
  KeepOn = FALSE;
  End();
}

/* Commits that cannot be, and what a commit says about seeing. */
static VOID Commits(VOID) {
  static const ULONG to2[TARGETS] = {0, 2, 2}, to1[TARGETS] = {0, 1, 2},
                     moved[TARGETS] = {1, DEX_NO_SOURCE, DEX_NO_SOURCE};
  VIDPN *v;
  DXGKARG_COMMITVIDPN off;

  /* Windows has not said yet that anything is to be seen. */
  Begin(17, 0);
  v = NewVidPn(moved);
  PinAll(v, FALSE);
  CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  CHECK(!S.Visible);
  Replace(v);
  Settle();
  for (ULONG i = 0; i < 2; i++) {
    const D3DKMDT_VIDPN_PRESENT_PATH path = *PathTo(TheVidPn, 1);

    Describe("impossible commit %u", i);
    if (i == 0)
      PathTo(TheVidPn, 1)->VidPnTargetId = 7;
    else
      PathTo(TheVidPn, 1)->VidPnSourceId = 7;
    CHECK(CommitRaw(TheVidPn, D3DDDI_ID_ALL, FALSE) ==
          STATUS_GRAPHICS_VIDPN_TOPOLOGY_NOT_SUPPORTED);
    for (ULONG k = 0; k < TheVidPn->Paths; k++)
      if (TheVidPn->Path[k].VidPnTargetId == 7 ||
          TheVidPn->Path[k].VidPnSourceId == 7)
        TheVidPn->Path[k] = path;
  }
  CHECK(CommitRaw(TheVidPn, 7, FALSE) ==
        STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE);
  Play(200 * MS);
  Alive(300, 40);

  Describe("a monitor changes to a source that is seen, and back");
  Visibility(1, FALSE);
  Play(100 * MS);
  CHECK(!Machine[0]->Showing());
  v = NewVidPn(to2);
  PinAll(v, FALSE);
  CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  Replace(v);
  Play(1500 * MS);
  CHECK(Machine[0]->Showing() && Machine[1]->Showing());
  v = NewVidPn(to1);
  PinAll(v, FALSE);
  CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  Replace(v);
  Play(1500 * MS);
  CHECK(!Machine[0]->Showing() && Machine[1]->Showing());

  Describe("the panel's path without power, and with it again");
  CHECK(S.Visible);
  RtlZeroMemory(&off, sizeof(off));
  off.hFunctionalVidPn = (D3DKMDT_HVIDPN)TheVidPn;
  off.AffectedVidPnSourceId = 0;
  off.MonitorConnectivityChecks = D3DKMDT_MCC_IGNORE;
  off.Flags.PathPoweredOff = TRUE;
  CHECK(Ddi.DxgkDdiCommitVidPn(Panel, &off) == STATUS_SUCCESS);
  CHECK(!S.Visible);
  off.Flags.PathPoweredOff = FALSE; /* neither on nor off: it stays */
  off.Flags.PathPowerTransition = TRUE;
  CHECK(Ddi.DxgkDdiCommitVidPn(Panel, &off) == STATUS_SUCCESS);
  CHECK(!S.Visible);
  CHECK(CommitOne(TheVidPn, 0, FALSE) == STATUS_SUCCESS);
  CHECK(S.Visible); /* Windows has not said it again */
  Play(500 * MS);

  Describe("no display at all");
  Flipping = FALSE;
  CHECK(CommitRaw(NULL, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  for (ULONG t = 0; t < TARGETS; t++)
    Shows[t] = DEX_NO_SOURCE;
  Play(500 * MS);
  CHECK(!Machine[0]->Showing() && !Machine[1]->Showing());
  Settle();
  End();
}

/* The pipes' threads get no processor for a while. */
static ULONG StartsAgain(ULONG p) {
  return ((const DEX_UNIT *)Attached[p])->Pipe.Counts.Restarts;
}
static VOID Sleepers(VOID) {
  ULONG overtaken;
  static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE},
                     all[TARGETS] = {0, 1, 2};

  Begin(18, 12);
  for (ULONG i = 0; i < 12; i++) {
    ULONG restarts;

    Describe("late once, round %u", i);
    Settle();
    CHECK(Show(both, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(300, 20);
    restarts = StartsAgain(0);
    K.Asleep = i % 2 == 0 ? ~0ull : 0;
    Machine[0]->Silent(1);
    Play((100 + Random(100)) * MS);
    Machine[0]->Silent(0);
    Play(Random(100) * MS);
    K.Asleep = 0;
    Play(4000 * MS);
    CHECK(StartsAgain(0) - restarts <= 1); /* one start for one cause */
    CHECK(Child.Connected[1]);
  }
  Describe("late, but it is hiding already");
  Settle();
  CHECK(Show(both, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  {
    const ULONG restarts = StartsAgain(0);

    LateHiding = TRUE;
    CHECK(Show(all, TRUE) == STATUS_SUCCESS);
    Play(1500 * MS);
    CHECK(!LateHiding && StartsAgain(0) == restarts);
    Alive(300, 20);
  }
  Describe("a commit that nobody works on");
  Settle();
  K.Asleep = ~0ull;
  {
    const ULONGLONG begin = K.Clock;

    CHECK(!NT_SUCCESS(Show(all, TRUE)) || K.Clock - begin < 1000 * MS);
    Want = (DEX_SIZE){1920, 1080};
    CHECK(!NT_SUCCESS(Show(all, FALSE)));
    CHECK(K.Clock - begin > 1900 * MS);
    Want = (DEX_SIZE){0, 0};
  }
  K.Asleep = 0;
  for (ULONG n = 0; n < TARGETS; n++)
    Visibility(n, TRUE);
  Play(3000 * MS);
  Alive(300, 20); /* as before */
  Settle();

  /* The next commit comes while the last one is still to be undone. */
  overtaken = 0;
  for (ULONG i = 0; i < 24; i++) {
    VIDPN *v = NewVidPn(all);
    ULONG news;

    Describe("a commit while the last one is undone, round %u", i);
    CHECK(Show(both, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Want = (DEX_SIZE){1920, 1080};
    PinAll(v, FALSE);
    Want = (DEX_SIZE){0, 0};
    for (ULONG n = 0; n < TARGETS; n++)
      Visibility(n, FALSE);
    news = Child.Indications;
    if (i < 21) /* it begins just before the end, and is overtaken */
      K.Asleep = K.Clock + 2000 * MS - i * 1000;
    else
      Machine[1]->Silent(1);
    {
      const NTSTATUS status = CommitOne(v, D3DDDI_ID_ALL, FALSE);

      CHECK((i != 0 && i < 21) || !NT_SUCCESS(status));
    }
    if (i < 21) {
      CHECK(CommitOne(v, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    } else {
      Machine[1]->Silent(0);
      (void)CommitOne(v, D3DDDI_ID_ALL, FALSE);
    }
    Replace(v);
    if (i < 21) {
      for (ULONG n = 0; n < TARGETS; n++) {
        MakeBuffers(n, 1920, 1080, D3DDDIFMT_A8R8G8B8);
        CHECK(Flip(n) == STATUS_SUCCESS);
        Visibility(n, TRUE);
      }
      Play(1500 * MS);
      if (Child.Indications == news) { /* else Windows commits again */
        Alive(300, 20);
        overtaken++;
      }
    }
    Settle();
  }
  printf("%u commits overtook another one\n", overtaken);
  CHECK(overtaken >= 5);
  End();
}

/* "Second screen only", and back to the panel while nobody works for the
 * monitor: the panel comes back, and no picture is free before its time. */
static VOID PanelBack(VOID) {
  static const ULONG second[TARGETS] = {DEX_NO_SOURCE, 0, DEX_NO_SOURCE},
                     both[TARGETS] = {0, 0, DEX_NO_SOURCE},
                     panel[TARGETS] = {0, DEX_NO_SOURCE, DEX_NO_SOURCE};
  ULONG stuck = 0;

  Begin(19, 12);
  for (ULONG i = 0; i < 24; i++) {
    const DEX_UNIT *unit;
    ULONGLONG begin, last;
    ULONG restarts;

    Describe("back to the panel, round %u", i);
    Settle();
    unit = Attached[0];
    Legacy = i / 8 == 1;
    Want = (DEX_SIZE){1920, 1080}; /* the same buffers on both */
    CHECK(Show(i % 3 == 2 ? both : second, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(300, 20);
    if (i % 2 == 0) { /* pulled, and the port's driver holds the worker */
      PORT *p = Port[0].Held != 0 && Port[0].Pipe == 1 ? &Port[0] : &Port[1];

      p->Blocked = K.Clock + 3000 * MS;
      Cable((ULONG)(p - Port), FALSE);
      Play(50 * MS);
      CHECK(!Child.Connected[1]);
    } else { /* it still shows its picture */
      K.Asleep = K.Clock + 3000 * MS;
    }
    begin = K.Clock;
    restarts = StartsAgain(0);
    CHECK(Show(panel, FALSE) == STATUS_SUCCESS);
    CHECK(K.Clock - begin > 1900 * MS && K.Clock - begin < 3000 * MS);
    CHECK(S.Visible && Shows[0] == 0 && unit->Held);
    stuck += unit->Joined != DEX_NO_SOURCE;
    Play(20 * MS);
    last = unit->Pipe.Last.Sequence;
    Play(80 * MS);
    CHECK(S.Now != 0);
    CHECK(unit->Pipe.Last.Sequence == last); /* no news for the one left behind */
    if (i % 4 == 3) { /* and to the monitor again before it is over */
      /* It starts again, so this may fail; the monitor comes back by itself. */
      if (!NT_SUCCESS(Show(both, FALSE)))
        Visibility(0, TRUE);
      Play(5000 * MS);
      CHECK(Child.Connected[1] && S.Visible);
    } else {
      Play(1200 * MS);
    }
    K.Asleep = 0;
    CHECK(unit->Late == 0 && (i % 2 == 0 || StartsAgain(0) == restarts + 1));
    Alive(300, 20);
    Want = (DEX_SIZE){0, 0};
    Port[0].Blocked = Port[1].Blocked = 0;
  }
  printf("%u times a picture was still read\n", stuck);
  CHECK(stuck >= 8);
  Legacy = FALSE;
  Settle();
  End();
}

static BOOLEAN Quiet(VOID) {
  ULONGLONG found[MACHINE_READS];

  for (ULONG p = 0; p < PIPES; p++)
    if (Machine[p]->Running() || Machine[p]->Reads(found) != 0)
      return FALSE;
  return TRUE;
}
/* The adapter loses its power: nothing reads any more, and nobody waits long. */
static VOID PowerStates(VOID) {
  static const ULONG both[TARGETS] = {0, 0, DEX_NO_SOURCE};

  Begin(20, 12);
  Settle();
  Describe("it has its power already");
  {
    const ULONG restarts = StartsAgain(0);

    Power(PowerDeviceD0, PowerActionNone);
    Play(500 * MS);
    CHECK(Child.Connected[1] && StartsAgain(0) == restarts);
  }
  for (ULONG i = 0; i < 12; i++) {
    const BOOLEAN stuck = i % 3 == 1;
    ULONGLONG begin;

    Describe("power off, round %u", i);
    Settle();
    CHECK(Show(both, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(300, 20);
    CHECK(!Quiet());
    if (stuck)
      K.Asleep = K.Clock + (i % 2 == 0 ? 2500 : 8000) * MS;
    for (ULONG n = 0; i % 3 == 2 && n < 2; n++)
      if (Port[n].Held != 0 && Port[n].Pipe == 1) /* one stands, one goes */
        Port[n].Blocked = K.Clock + 3000 * MS;
    begin = K.Clock;
    Power(PowerDeviceD3, i % 2 == 0 ? PowerActionShutdown : PowerActionSleep);
    CHECK(K.Clock - begin < 2100 * MS);
    CHECK(stuck || Quiet());
    Power(PowerDeviceD3, PowerActionShutdownOff);
    CHECK(K.Clock - begin < 4200 * MS);
    Play(700 * MS);
    CHECK(Child.Connected[0] && (stuck || !Child.Connected[1]));
    if (stuck && i % 2 != 0) {
      Power(PowerDeviceD0, PowerActionNone); /* while it is still held */
      CHECK(K.Clock - begin < 7000 * MS);
      Play(5000 * MS);
      CHECK(Quiet());
      Power(PowerDeviceD3, PowerActionSleep);
    }
    Play(1000 * MS);
    CHECK(Quiet());
    Source[0].MaxGap = 0;
    Play(500 * MS);
    CHECK(Source[0].MaxGap < 100 * MS); /* the panel's code goes on */
    if (i % 4 == 3) { /* a stop and a start without power between them */
      NoRegistry = FALSE;
      StopAdapter();
      RtlZeroMemory(Source, sizeof(Source));
      RtlZeroMemory(Receipts, sizeof(Receipts));
      CHECK(StartAdapter() == STATUS_SUCCESS);
      CHECK(Receipt(L"Wom1DisplayExtStart") == 0); /* it is written again */
      AskChildren();
      Vsync(TRUE);
    } else {
      Power(PowerDeviceD0, PowerActionNone);
    }
    Play(5000 * MS);
    CHECK(Child.Connected[1] && Child.Connected[2]);
    if (i % 4 == 0) { /* the registry is written again */
      RtlZeroMemory(Receipts, sizeof(Receipts));
      Leave(&Port[1], FALSE);
      Arrive(&Port[1]);
      CHECK(Receipt(L"Wom1DisplayExtPort") == 0);
    }
  }
  Settle();
  Power(PowerDeviceD3, PowerActionShutdown);
  NoRegistry = FALSE;
  End();
}

/* Windows switches one monitor off and on (DxgkDdiSetPowerState of the child). */
static VOID MonitorPower(ULONG target, DEVICE_POWER_STATE state) {
  CHECK(Ddi.DxgkDdiSetPowerState(Panel, target, state, PowerActionNone) ==
        STATUS_SUCCESS);
}
static NTSTATUS CommitFlags(BOOLEAN off, BOOLEAN transition) {
  DXGKARG_COMMITVIDPN a;

  RtlZeroMemory(&a, sizeof(a));
  a.hFunctionalVidPn = (D3DKMDT_HVIDPN)TheVidPn;
  a.AffectedVidPnSourceId = D3DDDI_ID_ALL;
  a.MonitorConnectivityChecks = D3DKMDT_MCC_IGNORE;
  a.Flags.PathPoweredOff = off;
  a.Flags.PathPowerTransition = transition;
  return Ddi.DxgkDdiCommitVidPn(Panel, &a);
}
static BOOLEAN PipePowered(ULONG p) {
  return ((const DEX_UNIT *)Attached[p])->Core.Powered;
}
static VOID MonitorSleeps(VOID) {
  ULONG resets, news;

  Begin(23, 12);
  for (ULONG i = 0; i < 12; i++) {
    Describe("monitor off, round %u", i);
    Settle();
    Alive(300, 20);
    resets = Machine[0]->Resets();
    news = Child.Indications;
    if (i % 4 == 3) /* the order that Windows had at a display-off */
      CHECK(CommitFlags(FALSE, TRUE) == STATUS_SUCCESS);
    MonitorPower(1, i % 2 == 0 ? PowerDeviceD3 : PowerDeviceD1);
    Play(1000 * MS);
    CHECK(!Machine[0]->Showing() && !PipePowered(0));
    CHECK(Machine[1]->Showing() && S.Visible); /* the others go on */
    CHECK(Child.Connected[1] && Child.Indications == news);
    MonitorPower(1, PowerDeviceD3); /* once more changes nothing */
    /* "DxgkDdiPresent operations must still be honored by the driver while
     * monitors are turned off." */
    Asleep = 1u << 1;
    Alive(1000, 20);
    Asleep = 0;
    switch (i % 4) {
    case 0:
      MonitorPower(1, PowerDeviceD0);
      break;
    case 1:
      Visibility(1, TRUE);
      break;
    case 2: /* only the monitor's own path says it */
      CHECK(CommitOne(TheVidPn, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
      break;
    default: /* a transition says nothing alone, but with a flip it does */
      Holding = 1;
      Play(200 * MS);
      CHECK(CommitFlags(FALSE, TRUE) == STATUS_SUCCESS);
      Play(1000 * MS);
      CHECK(!Machine[0]->Showing());
      Holding = DEX_NO_SOURCE;
      break;
    }
    Play(1500 * MS);
    CHECK(PipePowered(0) && Machine[0]->Showing());
    CHECK(Machine[0]->Resets() == resets && Child.Indications == news);
    Alive(300, 20);
  }
  Describe("off, and a commit that fails");
  MonitorPower(1, PowerDeviceD3);
  Play(500 * MS);
  S.FailCommit = 1;
  CHECK(CommitOne(TheVidPn, D3DDDI_ID_ALL, FALSE) ==
        STATUS_DEVICE_HARDWARE_ERROR);
  CHECK(S.FailCommit == 0);
  Play(2000 * MS);
  CHECK(!Machine[0]->Showing() && !PipePowered(0));
  CHECK(CommitOne(TheVidPn, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  Alive(300, 20);
  Describe("off, and then pulled and plugged");
  MonitorPower(1, PowerDeviceD3);
  Play(500 * MS);
  for (ULONG n = 0; n < 2; n++)
    if (Port[n].Pipe == 1) {
      Cable(n, FALSE);
      Play(1500 * MS);
      MonitorPower(1, PowerDeviceD3); /* it is gone: no failure */
      MonitorsIn(1u << n);
      break;
    }
  CHECK(Child.Connected[1]);
  /* Nobody has switched the new one off. */
  CHECK(((const DEX_UNIT *)Attached[0])->Asleep == DEX_AWAKE);
  Settle();
  Describe("off by the path, on by the monitor's power");
  CHECK(CommitFlags(TRUE, FALSE) == STATUS_SUCCESS);
  MonitorPower(1, PowerDeviceD3);
  Play(500 * MS);
  CHECK(!Machine[0]->Showing() && !PipePowered(0) && !S.Visible);
  CHECK(CommitOne(TheVidPn, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
  Play(1500 * MS);
  CHECK(Machine[0]->Showing() && S.Visible);
  End();
}
/* The adapter goes while both monitors show a picture, and nobody stops it. */
static VOID RemovedRunning(VOID) {
  Begin(28, 12);
  Settle();
  Describe("removed without a stop");
  CHECK(Machine[0]->Showing() && Machine[1]->Showing());
  Flipping = FALSE;
  Remove();
  for (ULONG t = 0; t < TARGETS; t++)
    Shows[t] = DEX_NO_SOURCE;
  for (ULONG i = 0; i < 2; i++)
    CHECK(Port[i].References == 0 && Port[i].Callback == NULL &&
          Port[i].Held == 0 && Port[i].Torn == 0);
  CHECK(Arrivals.Routine == NULL && K.Files == 0);
  CHECK(K.Pool == 0 && Contiguous == 0);
}
/* The adapter was off, and Windows commits the very same paths again. */
static VOID SamePaths(VOID) {
  Begin(24, 12);
  for (ULONG i = 0; i < 4; i++) {
    Describe("the same paths after a pause, round %u", i);
    Settle();
    Alive(300, 20);
    Power(PowerDeviceD3, PowerActionSleep);
    Play(300 * MS);
    Power(PowerDeviceD0, PowerActionNone);
    Play(5000 * MS);
    CHECK(Child.Connected[1] && Child.Connected[2]);
    CHECK(CommitOne(TheVidPn, D3DDDI_ID_ALL, FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    CHECK(Machine[0]->Showing() && Machine[1]->Showing());
    Alive(300, 20);
  }
  /* Another monitor, without the mode of the path. */
  Describe("the paths go off with another monitor");
  {
    DEX_UNIT *u = (DEX_UNIT *)Attached[0];
    DEX_MODES *m = (DEX_MODES *)DexModesBegin(u);
    ULONG i;

    CHECK(m->List.Count != 0u);
    for (i = 0; i < m->Count; i++)
      m->Timings[i].H.Active += 8;
    DexModesEnd(u);
    CHECK(CommitFlags(TRUE, FALSE) == STATUS_SUCCESS);
    for (i = 0; i < m->Count; i++)
      m->Timings[i].H.Active -= 8;
  }
  End();
}

/* Windows destroys the picture on the screen: it switches the planes off, and
 * a moment later the memory belongs to somebody else. */
static VOID NoPlanes(VOID) {
  static const ULONG shows[2][TARGETS] = {{0, 0, DEX_NO_SOURCE}, {0, 1, 1}};

  Begin(22, 12);
  for (ULONG i = 0; i < 8; i++) {
    const ULONG n = i & 1;
    DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 a;

    Describe("no planes, round %u", i);
    Settle();
    CHECK(Show(shows[n], FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(300, 20);
    Holding = n;
    Play(200 * MS);
    CHECK(Machine[0]->Showing());
    if (n != 0) { /* only layer 1 goes, which was not there: told, and no more */
      DXGK_MULTIPLANE_OVERLAY_PLANE3 off, *planes[1] = {&off};

      RtlZeroMemory(&a, sizeof(a));
      RtlZeroMemory(&off, sizeof(off));
      a.VidPnSourceId = n;
      a.PlaneCount = 1;
      a.ppPlanes = planes;
      off.LayerIndex = 1;
      off.PresentId = OffAlone = ++PresentIds;
      OffReports = 0;
      CHECK(Ddi.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(
                Panel, &a) == STATUS_SUCCESS);
      Play(100 * MS);
      CHECK(OffReports == 2 && Machine[0]->Showing() && Machine[1]->Showing());
      OffAlone = 0;
    }
    BlackReports = NullSyncs = 0;
    RtlZeroMemory(&a, sizeof(a));
    a.VidPnSourceId = n;
    a.OutputFlags.Value = 0xff;
    CHECK(Ddi.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3(Panel, &a) ==
          STATUS_SUCCESS);
    CHECK(a.VidPnSourceId == n && a.OutputFlags.Value == 0);
    Play(100 * MS);
    CHECK(!Machine[0]->Showing() && (n == 0 || !Machine[1]->Showing()));
    /* As the panel's code reports it: layer 0, identifier 0, once a screen. */
    CHECK(BlackReports == 2);
    /* And then syncs with the last address, for "Windows expects" one. */
    CHECK(NullSyncs == 0);
    CHECK(PipeReceipt[0].NoPlanes == i + 1 &&
          PipeReceipt[1].NoPlanes == (i + 1) / 2);
    if (n != 0) { /* the panel keeps its last picture */
      for (ULONG b = 0; b < BUFFERS; b++)
        Source[n].Buffer[b].Sequence = 0;
      Source[n].Complete = Source[n].Newest;
      Source[n].Waiting = 0;
      CheckReads();
    }
    Play(200 * MS);
    Holding = DEX_NO_SOURCE;
    Alive(500, 20); /* the next picture is an ordinary one */
  }
  End();
}

/* The monitor says something, but it is the same one. */
static VOID SameMonitor(VOID) {
  ULONG before;

  Begin(19, 40);
  Settle();
  before = Child.Indications;
  for (ULONG i = 0; i < 6; i++) {
    Describe("pulse %u", i);
    Pulse(0);
    Play(1000 * MS);
  }
  for (ULONG i = 0; i < 3; i++) {
    Machine[0]->Again();
    Play(1000 * MS);
  }
  CHECK(Child.Indications == before);
  Describe("pulled and plugged at once");
  Plug(0, FALSE);
  Plug(0, TRUE);
  Play(3000 * MS);
  CHECK(Child.Connected[1] && Child.Indications == before + 2);
  Describe("news of an earlier connection");
  Port[0].Epoch--;
  Event(&Port[0], ApplePortEventHpd, 0);
  Event(&Port[0], ApplePortEventGoing, 0);
  Port[0].Epoch++;
  Play(1000 * MS);
  CHECK(Child.Connected[1] && Child.Indications == before + 2 &&
        Port[0].Held != 0);
  Describe("the port refuses");
  Cable(0, FALSE);
  Play(1500 * MS);
  CHECK(Port[0].Refused == 0); /* nobody asks for what is gone */
  Port[0].RefuseAcquire = TRUE;
  MonitorsIn(1);
  CHECK(!Child.Connected[1] && Port[0].Refused >= 1 && Port[0].Refused <= 4);
  Port[0].RefuseAcquire = FALSE;
  Settle();
  /* Windows asks for the children late. */
  Describe("asked late");
  StopAdapter();
  RtlZeroMemory(Source, sizeof(Source));
  CHECK(StartAdapter() == STATUS_SUCCESS);
  Play(5000 * MS);
  AskChildren();
  CHECK(ConnectedTargets() == 7);
  Vsync(TRUE);
  Settle();
  Describe("vertical sync off and on");
  for (ULONG i = 0; i < 20; i++) {
    /* The panel forgets a flip that is under way then, as it does today; a
     * monitor must not. */
    Holding = 0;
    Play(50 * MS);
    Vsync(FALSE);
    Play(Random(60) * MS);
    Vsync(TRUE);
    Holding = DEX_NO_SOURCE;
    Play(Random(60) * MS);
  }
  Alive(300, 20);
  End();
}

/* One pipe, two ports: the second one waits for its turn. */
static VOID OnePipe(VOID) {
  RowsOfPipes = 1;
  NewWorld(20, 40);
  RowsOfPipes = PIPES;
  CHECK(StartAdapter() == STATUS_SUCCESS);
  CHECK(Sources == 2 && Children == 2);
  Describe("one pipe for two ports");
  AskChildren();
  Vsync(TRUE);
  MonitorsIn(3);
  for (ULONG i = 0; i < 6; i++) {
    const ULONG first = Port[1].Held != 0;

    CHECK(Child.Connected[1] && Port[first].Held != 0 &&
          Port[1 - first].Held == 0);
    Cable(first, FALSE);
    Play(4000 * MS);
    CHECK(Child.Connected[1] && Port[1 - first].Held != 0);
    MonitorsIn(1u << first);
  }
  End();
}

/* The ports come and go in a thread of their own while the adapter stops. */
static volatile LONG PortsEnd;
static VOID PortsThread(PVOID context) {
  while (PortsEnd == 0) {
    PORT *p = &Port[Random(2)];

    if (!p->Exists)
      Arrive(p);
    else if (Random(3) == 0)
      Stay(p);
    else
      Leave(p, Random(2) != 0);
    for (ULONG i = Random(30); i != 0; i--)
      Others();
  }
  PsTerminateSystemThread(STATUS_SUCCESS);
}
static VOID Race(VOID) {
  Begin(30, 6);
  for (ULONG i = 0; i < 60; i++) {
    OBJECT_ATTRIBUTES attributes;
    HANDLE handle;

    Describe("ports and stop, round %u", i);
    for (ULONG n = 0; n < 2; n++)
      Cable(n, Port[n].Exists);
    Play(Random(3) * 300 * MS);
    InitializeObjectAttributes(&attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    PortsEnd = 0;
    CHECK(PsCreateSystemThread(&handle, 0, &attributes, NULL, NULL, PortsThread,
                               NULL) == STATUS_SUCCESS);
    Play(Random(400));
    PortsRace = K.Yields = TRUE;
    StopAdapter();
    PortsEnd = 1;
    KeWaitForSingleObject(handle, Executive, KernelMode, FALSE, NULL);
    Unreference(handle);
    PortsRace = K.Yields = FALSE;
    CHECK(StartAdapter() == STATUS_SUCCESS);
    AskChildren();
    Vsync(TRUE);
  }
  Settle();
  End();
}

/* Two processors: an interrupt comes in the middle of a report. */
static VOID Processors(ULONG seed) {
  static const ULONG shows[3][TARGETS] = {{0, 0, 0}, {0, 1, 2}, {1, 1, 0}};

  Begin(40 + seed, 30);
  Describe("two processors, seed %u", seed);
  TwoProcessors = TRUE;
  Settle();
  for (ULONG i = 0; i < 6; i++) {
    CHECK(Show(shows[Random(3)], FALSE) == STATUS_SUCCESS);
    Play(1500 * MS);
    Alive(1000, 20);
  }
  End();
}

/* A story that leaves memory behind or a pipe off gets a process of its own. */
int fork(void);
int waitpid(int Process, int *Status, int Options);
static VOID Apart(VOID (*story)(VOID)) {
  int status = 0;
  int process;

  fflush(NULL);
  process = fork();
  CHECK(process >= 0);
  if (process == 0) {
    story();
    fflush(NULL);
    exit(0);
  }
  CHECK(waitpid(process, &status, 0) == process);
  CHECK(status == 0);
}

#define SEEDS (getenv("DEX_SEEDS") != NULL ? (ULONG)atoi(getenv("DEX_SEEDS")) : 6u)

/* Windows has unloaded the panel's code without a finished removal (EXP3181).
 * Nothing of this layer may run after that, and nothing may be asked of the
 * hardware or of Windows' display code while it ends. */
static VOID Unload(ULONG running) {
  const LONG memory = Contiguous;

  Interrupts = Flipping = FALSE;
  S.Started = S.Visible = FALSE; /* the panel's code answers for its own */
  Unloading = TRUE;
  Ddi.DxgkDdiUnload();
  CHECK(PanelUnloads == 1);
  CHECK(Receipt(L"Wom1DisplayExtUnload") == running);
  CHECK(K.Threads == 0 && K.Timers == 0);
  for (ULONG i = 0; i < 32; i++)
    CHECK(Dpcs[i] == NULL);
  for (ULONG i = 0; i < 16; i++)
    CHECK(KTimers[i].Timer == NULL);
  for (ULONG i = 0; i < 2; i++)
    CHECK(Port[i].References == 0 && Port[i].Callback == NULL &&
          Port[i].Leaves == NULL);
  /* A call that was on its way: it finds nothing, and does no harm. */
  for (ULONG p = 0; p < PIPES && running != 0xffffffffu; p++) {
    DEX_UNIT *u = (DEX_UNIT *)Attached[p];
    const DCP_BACKEND_CONFIG *c = &u->Backend.Config;

    CHECK(c->Io->Read32(c->Io->Context, DcpBlockCpu, 0) == ~0u);
    CHECK(c->Io->Read64(c->Io->Context, DcpBlockCpu, 0) == ~0ull);
    c->Io->Write32(c->Io->Context, DcpBlockCpu, 0, 0);
    c->Io->Write64(c->Io->Context, DcpBlockCpu, 0, 0);
    c->Os->Free(c->OsContext, &u->Backend.Roots[0][0]);
    DexFlipsShown(u, 0);
  }
  CHECK(Contiguous == memory); /* a coprocessor may still read it */
}
static VOID UnloadRunning(VOID) {
  Begin(40, 12);
  Settle();
  Describe("unloaded while two monitors show pictures");
  CHECK(K.Threads == PIPES);
  Unload(PIPES);
}
static VOID UnloadHeld(VOID) {
  ULONG n;

  Begin(41, 0);
  Settle();
  Describe("unloaded while a worker is inside the port's driver");
  n = Port[0].Pipe == 1 ? 0 : 1;
  Port[n].Blocked = K.Clock + 3000 * MS;
  Cable(n, FALSE);
  Play(400 * MS);
  CHECK(Port[n].Held != 0);
  Unload(PIPES);
}
static ULONG Moment;
static VOID UnloadBetween(VOID) {
  Begin(42 + Moment, 12);
  if (Moment % 2 != 0) { /* else its first start */
    Settle();
    Cable(0, FALSE);
    Play(1500 * MS);
  }
  Describe("unloaded %u ms after a new cable", Moment * 7);
  Cable(0, TRUE);
  Plug(0, TRUE);
  Play(Moment * 7 * MS);
  Unload(PIPES);
}
static VOID UnloadStopped(VOID) {
  Begin(91, 12);
  Settle();
  Describe("unloaded after the stop, without the removal");
  StopAdapter();
  Unload(0xffffffffu);
}
static VOID UnloadRemoved(VOID) {
  Begin(92, 12);
  Settle();
  Describe("unloaded after the removal, as always");
  End();
  Unload(0xffffffffu);
}

int main(int argc, char **argv) {
  pthread_mutex_init(&Baton, NULL);
  for (ULONG i = 0; i < THREADS; i++)
    pthread_cond_init(&TurnChanged[i], NULL);
  Thread[0].Used = Thread[0].Turn = TRUE;
  if (argc != 6)
    return 2;
  for (ULONG p = 0; p < PIPES; p++)
    Machine[p]->Load(argv + 1);
  PanelAlone();
  Apart(Dead);
  Apart(DeadAtPower);
  Apart(UnloadRunning);
  Apart(UnloadHeld);
  for (Moment = 0; Moment < 40; Moment++)
    Apart(UnloadBetween);
  Apart(UnloadStopped);
  Apart(UnloadRemoved);
  Apart(Stages);
  Presents();
  NoMonitor();
  Moves();
  Commits();
  Sleepers();
  PanelBack();
  PowerStates();
  MonitorSleeps();
  RemovedRunning();
  SamePaths();
  NoPlanes();
  TwoLines();
  SameMonitor();
  OnePipe();
  Race();
  for (ULONG seed = 1; seed <= 3; seed++)
    Processors(seed);
  Questions();
  WrongRows();
  OldReceipts();
  Failures();
  Restarts();
  Silence();
  PanelRefuses();
  Pulled();
  PortLeaves();
  Topologies();
  FailedCalls();
  for (ULONG seed = 1; seed <= SEEDS; seed++)
    Routes(seed, seed % 2 == 0 ? 0 : 40, 8);
  for (ULONG seed = 1; seed <= SEEDS; seed++)
    Storm(seed, seed % 2 == 0 ? 0 : 40);
  printf("OK\n");
  return 0;
}
