/* SPDX-License-Identifier: MIT */
/*
 * DriverEntry (driver.c) and the registration of the external display
 * (display_ext_windows.c), real sources with the real Windows headers:
 * without a table of display pipes in the firmware, and with a table while the
 * switch is off, the driver behaves as before.  A table that the driver refuses
 * costs the pipes, never the panel.  tests/test_display_ext.py
 */
#include "interrupt.c" /* the panel's own resource parser, also its statics */

#include "display_ext.h"

int printf(const char *format, ...);
void abort(void);
void *calloc(size_t count, size_t size);

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      printf("%s:%d: %s\n", __FILE__, __LINE__, #x);                           \
      abort();                                                                 \
    }                                                                          \
  } while (0)

DRIVER_INITIALIZE DriverEntry;
VOID DexRegisterReal(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath,
                     DRIVER_INITIALIZATION_DATA *Initialization);

/* ---- Windows --------------------------------------------------------------- */

static struct {
  BOOLEAN Base; /* the driver without the external display */
  int Table;    /* bytes of the table, 0 = none */
  int Switch;   /* -1 = absent */
  ULONG SwitchType;
  BOOLEAN NoFirmware; /* the firmware's tables cannot be asked for */
  char Log[4096];
  ULONG LogSize;
  DRIVER_INITIALIZATION_DATA Got;
  ULONG Hidden, TableReceipt;
} W;

static struct {
  DCP_TABLE_HEADER H;
  DCP_TABLE_PIPE P[2];
} T;

static void Log(const char *what) {
  while (*what && W.LogSize < sizeof(W.Log) - 1)
    W.Log[W.LogSize++] = *what++;
  W.Log[W.LogSize++] = '\n';
}

VOID AdmissionDisplayExtRegister(PDRIVER_OBJECT DriverObject,
                                 PUNICODE_STRING RegistryPath,
                                 DRIVER_INITIALIZATION_DATA *Initialization) {
  if (!W.Base)
    DexRegisterReal(DriverObject, RegistryPath, Initialization);
}
VOID AdmissionBugcheckDisplayRegister(PUNICODE_STRING RegistryPath,
                                      DRIVER_INITIALIZATION_DATA *Data) {
  Log("bugcheck");
}
VOID AdmissionRememberDriverObject(PDRIVER_OBJECT DriverObject) {
  Log("driver object");
}
VOID AdmissionRememberServicePath(PUNICODE_STRING RegistryPath) {
  Log("service path");
}
NTSTATUS AdmissionNativeStagingInitialize(VOID) {
  Log("staging");
  return STATUS_SUCCESS;
}
VOID AdmissionRecordService(PUNICODE_STRING RegistryPath, PCWSTR Name,
                            ULONG Value) {
  char line[80];
  ULONG n = 0;

  if (!wcscmp(Name, L"Wom1DisplayExtHidden")) {
    W.Hidden = Value;
    return;
  }
  if (!wcscmp(Name, L"Wom1DisplayExtTable")) {
    W.TableReceipt = Value;
    return;
  }
  while (Name[n] && n < 78) {
    line[n] = (char)Name[n];
    n++;
  }
  line[n] = 0;
  Log(line);
}
NTSTATUS DxgkInitialize(PDRIVER_OBJECT DriverObject,
                        PUNICODE_STRING RegistryPath,
                        PDRIVER_INITIALIZATION_DATA Data) {
  Log("initialize");
  W.Got = *Data;
  return STATUS_SUCCESS;
}
SIZE_T RtlCompareMemory(const VOID *A, const VOID *B, SIZE_T Length) {
  SIZE_T n = 0;

  while (n < Length && ((const UCHAR *)A)[n] == ((const UCHAR *)B)[n])
    n++;
  return n;
}
BOOLEAN AdmissionRecordDdiStatus(ULONG Id, NTSTATUS Status, ULONG Operation,
                                 ULONGLONG Allocation, ULONGLONG Object) {
  return FALSE;
}
NTSTATUS AuxKlibInitialize(VOID) {
  return W.NoFirmware ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
}
/* What an earlier start of Windows has left; the names are the driver's. */
static ULONG Deleted;
NTSTATUS RtlDeleteRegistryValue(ULONG Relative, PCWSTR Path, PCWSTR Name) {
  CHECK(Relative == RTL_REGISTRY_ABSOLUTE && Path[0] == L'\\');
  for (ULONG n = 0; n < 14; n++) /* only our own ones */
    CHECK(Name[n] == L"Wom1DisplayExt"[n]);
  CHECK(W.Hidden == 777 && W.TableReceipt == 777); /* before anything is written */
  Deleted++;
  return STATUS_OBJECT_NAME_NOT_FOUND;
}
NTSTATUS AuxKlibGetSystemFirmwareTable(ULONG Provider, ULONG Id, PVOID Buffer,
                                       ULONG Length, PULONG Got) {
  CHECK(Provider == 0x41435049 && Id == DCP_TABLE_SIGNATURE);
  if (W.Table == 0) {
    *Got = 0;
    return STATUS_INVALID_DEVICE_REQUEST;
  }
  *Got = (ULONG)W.Table;
  if (Length < (ULONG)W.Table)
    return STATUS_BUFFER_TOO_SMALL;
  RtlCopyMemory(Buffer, &T, (size_t)W.Table);
  return STATUS_SUCCESS;
}
VOID RtlInitUnicodeString(PUNICODE_STRING S, PCWSTR Text) {
  S->Buffer = (PWSTR)Text;
  S->Length = (USHORT)(wcslen(Text) * 2);
  S->MaximumLength = S->Length + 2;
}
size_t wcslen(const wchar_t *s) {
  size_t n = 0;
  while (s[n])
    n++;
  return n;
}
int wcscmp(const wchar_t *a, const wchar_t *b) {
  while (*a && *a == *b)
    a++, b++;
  return *a - *b;
}
NTSTATUS ZwOpenKey(PHANDLE Key, ACCESS_MASK Access, POBJECT_ATTRIBUTES A) {
  if (A->RootDirectory == NULL) {
    *Key = (HANDLE)1;
    return STATUS_SUCCESS;
  }
  CHECK(A->RootDirectory == (HANDLE)1 && A->ObjectName->Length == 20);
  *Key = (HANDLE)2;
  return STATUS_SUCCESS;
}
NTSTATUS ZwQueryValueKey(HANDLE Key, PUNICODE_STRING Name,
                         KEY_VALUE_INFORMATION_CLASS Class, PVOID Data,
                         ULONG Length, PULONG Got) {
  KEY_VALUE_PARTIAL_INFORMATION *value = Data;

  CHECK(Key == (HANDLE)2 && Name->Length == 20);
  if (W.Switch < 0)
    return STATUS_OBJECT_NAME_NOT_FOUND;
  value->Type = W.SwitchType;
  value->DataLength = 4;
  *(ULONG *)value->Data = (ULONG)W.Switch;
  return STATUS_SUCCESS;
}
NTSTATUS ZwClose(HANDLE Key) { return STATUS_SUCCESS; }

static WCHAR Path[400] = L"\\Registry\\Machine\\Service";
static USHORT PathLength = 25 * 2;
static BOOLEAN NoFirmware;
static void Load(BOOLEAN base, int table, int value) {
  UNICODE_STRING path = {PathLength, sizeof(Path), Path};

  RtlZeroMemory(&W, sizeof(W));
  W.NoFirmware = NoFirmware;
  Deleted = 0;
  W.Base = base;
  W.Table = table;
  W.Switch = value;
  W.SwitchType = REG_DWORD;
  W.Hidden = W.TableReceipt = 777;
  CHECK(DriverEntry((PDRIVER_OBJECT)(ULONG_PTR)1, &path) == STATUS_SUCCESS);
  /* Without a table they stay: evidence of the start before (E7_FIRST_CHECK). */
  CHECK(base || (Deleted >= 11) == (PathLength < 512 && table != 0));
  CHECK(table != 0 || Deleted == 0);
}

/* ---- the start --------------------------------------------------------------- */

#define ROWS 128
static union {
  CM_RESOURCE_LIST L;
  UCHAR Bytes[sizeof(CM_RESOURCE_LIST) +
              ROWS * sizeof(CM_PARTIAL_RESOURCE_DESCRIPTOR)];
} Given, Panel;
static DXGKRNL_INTERFACE Windows;
static const CM_RESOURCE_LIST *Seen;
static ULONG Starts;
static BOOLEAN NoInformation;

static VOID Row(CM_RESOURCE_LIST *l, UCHAR type, USHORT flags, ULONGLONG start,
                ULONG length) {
  CM_PARTIAL_RESOURCE_LIST *p = &l->List[0].PartialResourceList;
  CM_PARTIAL_RESOURCE_DESCRIPTOR *d = &p->PartialDescriptors[p->Count++];

  l->Count = 1;
  l->List[0].InterfaceType = ACPIBus;
  p->Version = p->Revision = 1;
  CHECK(p->Count <= ROWS);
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
#define MEMORY(l, s, n) Row(l, CmResourceTypeMemory, 0, s, n)
#define EDGE(l, v) Row(l, CmResourceTypeInterrupt, CM_RESOURCE_INTERRUPT_LATCHED, v, 0)
#define LEVEL(l, v)                                                            \
  Row(l, CmResourceTypeInterrupt, CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE, v, 0)

static VOID PanelRows(CM_RESOURCE_LIST *l) {
  MEMORY(l, J313_AGX_ABI_ADMISSION_POWER_BROKER_BASE,
         J313_AGX_ABI_ADMISSION_POWER_BROKER_SIZE);
  EDGE(l, 100);
  LEVEL(l, 101);
}
static VOID PipeRows(CM_RESOURCE_LIST *l, ULONG n) {
  const DCP_TABLE_PIPE *p = &T.P[n];

  MEMORY(l, p->Block[DcpBlockFirmwareDart].Base,
         (ULONG)p->Block[DcpBlockFirmwareDart].Size);
  MEMORY(l, p->Block[DcpBlockDisplayDart].Base,
         (ULONG)p->Block[DcpBlockDisplayDart].Size);
  MEMORY(l, p->Block[DcpBlockCpu].Base, (ULONG)p->Block[DcpBlockCpu].Size);
  LEVEL(l, 200 + 2 * n);
  LEVEL(l, 201 + 2 * n);
}
static VOID Begin(VOID) {
  RtlZeroMemory(&Given, sizeof(Given));
  RtlZeroMemory(&Panel, sizeof(Panel));
  PanelRows(&Panel.L);
}

static NTSTATUS APIENTRY WindowsInformation(HANDLE Device,
                                            PDXGK_DEVICE_INFO Information) {
  CHECK(Device == Windows.DeviceHandle);
  if (NoInformation)
    return STATUS_DEVICE_NOT_READY;
  RtlZeroMemory(Information, sizeof(*Information));
  Information->TranslatedResourceList = &Given.L;
  Information->DockingState = 7;
  return STATUS_SUCCESS;
}

/* The panel's start, reduced to what it does with the interface. */
NTSTATUS AdmissionDdiStartDeviceGated(PVOID Context, PDXGK_START_INFO Info,
                                      PDXGKRNL_INTERFACE Interface,
                                      PULONG Sources, PULONG Children) {
  ADMISSION_CONTEXT *context = Context;
  DXGKRNL_INTERFACE same = *Interface;
  PHYSICAL_ADDRESS broker;
  ULONG edge, level;

  Starts++;
  same.DxgkCbGetDeviceInformation = Windows.DxgkCbGetDeviceInformation;
  CHECK(RtlCompareMemory(&same, &Windows, sizeof(same)) == sizeof(same));
  context->Interface = *Interface;
  *Sources = 1;
  *Children = 1;
  if (NoInformation)
    return context->Interface.DxgkCbGetDeviceInformation(
        context->Interface.DeviceHandle, &context->DeviceInformation);
  CHECK(context->Interface.DxgkCbGetDeviceInformation(
            context->Interface.DeviceHandle, &context->DeviceInformation) ==
        STATUS_SUCCESS);
  CHECK(context->DeviceInformation.DockingState == 7);
  Seen = context->DeviceInformation.TranslatedResourceList;
  return AdmissionFindBrokerResource((PCM_RESOURCE_LIST)Seen, &broker, &edge,
                                     &level);
}

static NTSTATUS Start(VOID) {
  ADMISSION_CONTEXT *context = calloc(1, sizeof(*context));
  static DXGK_START_INFO info;
  ULONG sources = 9, children = 9, before = Starts;
  NTSTATUS status;

  for (ULONG i = 0; i < sizeof(Windows) / sizeof(PVOID); i++)
    ((ULONG_PTR *)&Windows)[i] = 0x1000 + i;
  Windows.Size = sizeof(Windows);
  Windows.DxgkCbGetDeviceInformation = WindowsInformation;
  Seen = NULL;
  status = W.Got.DxgkDdiStartDevice(context, &info, &Windows, &sources,
                                    &children);
  CHECK(Starts == before + 1 && sources == 1 && children == 1);
  CHECK(RtlCompareMemory(&context->Interface, &Windows, sizeof(Windows)) ==
        sizeof(Windows));
  return status; /* the context stays: Seen may point into it */
}

static BOOLEAN SeesOnlyPanel(VOID) {
  const ULONG bytes = (ULONG)(
      (PUCHAR)&Panel.L.List[0].PartialResourceList
          .PartialDescriptors[Panel.L.List[0].PartialResourceList.Count] -
      Panel.Bytes);

  return RtlCompareMemory(Seen, &Panel, bytes) == bytes;
}

static VOID MakeTable(VOID) {
  UCHAR sum = 0;

  RtlZeroMemory(&T, sizeof(T));
  T.H.Signature = DCP_TABLE_SIGNATURE;
  T.H.Length = sizeof(T);
  T.H.Version = DCP_TABLE_VERSION;
  T.H.HeaderSize = sizeof(T.H);
  T.H.PipeCount = 2;
  T.H.PipeSize = sizeof(T.P[0]);
  T.H.RangeSize = sizeof(DCP_TABLE_RANGE);
  for (ULONG n = 0; n < 2; n++) {
    DCP_TABLE_PIPE *p = &T.P[n];
    ULONGLONG base = 0x270000000ull + n * 0x100000000ull;

    p->Pipe = 1 + n;
    RtlCopyMemory(p->Name, "dcpext,t8103", 12);
    p->LineCount = 2;
    p->SegmentCount = 1;
    p->RegisterCount = 7;
    p->TableStart = 0x9e0000000ull + n * 0x10000000ull;
    p->TableEnd = p->TableStart + 0x20000;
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
    p->Segments[0].Physical = p->TableStart + 0x2000000;
    p->Segments[0].Size = 0x8000;
    for (ULONG i = 0; i < 7; i++) {
      p->Registers[i].Base = base + i * 0x1000000;
      p->Registers[i].Size = 0x4000;
    }
  }
  for (ULONG i = 0; i < sizeof(T); i++)
    sum = (UCHAR)(sum + ((PUCHAR)&T)[i]);
  T.H.Checksum = (UCHAR)-sum;
}

#define SAME(a, b) (RtlCompareMemory(&(a), &(b), sizeof(a)) == sizeof(a))

int main(void) {
  DRIVER_INITIALIZATION_DATA base, got;
  static char log[4096];
  DEX_RESOURCES found;
  DCP_TABLE table;

  MakeTable();
  CHECK(DcpTableOpen(&table, &T, sizeof(T)) == DcpTableOk);
  Load(TRUE, 0, -1);
  base = W.Got;
  RtlCopyMemory(log, W.Log, sizeof(log));

  /* No table: the same callbacks, the same calls, whatever the switch says. */
  for (int value = -1; value <= 1; value++) {
    Load(FALSE, 0, value);
    CHECK(SAME(W.Got, base) && SAME(W.Log, log));
    CHECK(W.TableReceipt == 777 && W.Hidden == 777);
  }
  /* A table that cannot be used: StartDevice alone, and the panel starts though
   * the rows of the pipes are there. */
  for (int i = 0; i < 5; i++) {
    const USHORT length = PathLength;

    if (i == 0)
      T.P[0].LineCount++;
    NoFirmware = i == 2;
    if (i >= 3) /* no room for the name of the service: no receipts */
      PathLength = 700;
    Load(FALSE, i == 1 ? 1 << 20 : (int)sizeof(T), i == 4 ? 0 : 1);
    if (i == 0)
      T.P[0].LineCount--;
    NoFirmware = FALSE;
    PathLength = length;
    CHECK(SAME(W.Log, log));
    CHECK(W.TableReceipt == (i < 3 ? DcpTableShape : 777u));
    got = W.Got;
    CHECK(got.DxgkDdiStartDevice != base.DxgkDdiStartDevice);
    got.DxgkDdiStartDevice = base.DxgkDdiStartDevice;
    CHECK(SAME(got, base));
    Begin();
    PanelRows(&Given.L);
    PipeRows(&Given.L, 0);
    PipeRows(&Given.L, 1);
    CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel());
    CHECK(W.Hidden == (i < 3 ? 10u : 777u));
    Begin();
    PanelRows(&Given.L);
    CHECK(Start() == STATUS_SUCCESS && Seen == &Given.L);
  }

  /* A table and the switch off, 0, or of another type: StartDevice alone. */
  for (int value = -1; value <= 2; value++) {
    Load(FALSE, sizeof(T), value == 1 ? -1 : value);
    CHECK(SAME(W.Log, log) && W.TableReceipt == 777);
    got = W.Got;
    CHECK(got.DxgkDdiStartDevice != base.DxgkDdiStartDevice);
    got.DxgkDdiStartDevice = base.DxgkDdiStartDevice;
    CHECK(SAME(got, base));
  }

  /* The pipes' rows would stop the panel's own parser ... */
  Begin();
  PanelRows(&Given.L);
  PipeRows(&Given.L, 0);
  PipeRows(&Given.L, 1);
  got = W.Got;
  W.Got = base;
  CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR);
  W.Got = got;
  /* ... and are hidden, in any order behind the panel's (ExtPipes.asl.inc). */
  CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel() && W.Hidden == 10);
  Begin();
  PanelRows(&Given.L);
  PipeRows(&Given.L, 1);
  PipeRows(&Given.L, 0);
  CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel() && W.Hidden == 10);
  CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel());
  /* The list an adapter was given stays while others start and stop. */
  for (int i = 0; i < 20; i++) {
    const CM_RESOURCE_LIST *first;

    CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel());
    first = Seen;
    for (int k = 0; k < 3; k++) {
      CHECK(Start() == STATUS_SUCCESS && Seen != first);
      Seen = first;
      CHECK(SeesOnlyPanel());
    }
  }

  /* Windows gives no list: its answer, and nothing left from the last start. */
  NoInformation = TRUE;
  for (int i = 0; i < 4; i++)
    CHECK(Start() == STATUS_DEVICE_NOT_READY && W.Hidden == 0);
  NoInformation = FALSE;

  /* Nothing to hide: Windows' own list, not a copy. */
  Begin();
  PanelRows(&Given.L);
  CHECK(Start() == STATUS_SUCCESS && Seen == &Given.L && W.Hidden == 0);
  /* A row that is nobody's: behind the panel's it is hidden with its lines ... */
  for (int first = 0; first < 2; first++) {
    Begin();
    PanelRows(&Given.L);
    if (!first)
      PipeRows(&Given.L, 0);
    MEMORY(&Given.L, 0x500000000ull, 0x4000);
    LEVEL(&Given.L, 300);
    if (first)
      PipeRows(&Given.L, 0);
    CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel() && W.Hidden == 7);
  }
  /* ... and among the panel's own ones it is for the panel's parser. */
  Begin();
  MEMORY(&Given.L, 0x500000000ull, 0x4000);
  Panel.L.List[0].PartialResourceList.Count = 0;
  MEMORY(&Panel.L, 0x500000000ull, 0x4000);
  PanelRows(&Given.L);
  PanelRows(&Panel.L);
  LEVEL(&Given.L, 300);
  LEVEL(&Panel.L, 300);
  PipeRows(&Given.L, 0);
  CHECK(Start() == STATUS_DEVICE_CONFIGURATION_ERROR && SeesOnlyPanel());

  /* Rows that do not match exactly are hidden too, but the pipe stays off. */
  for (int i = 0; i < 12; i++) {
    static UCHAR copy[2048];
    CM_PARTIAL_RESOURCE_LIST *rows;
    BOOLEAN whole;

    Begin();
    PanelRows(&Given.L);
    PipeRows(&Given.L, 1);
    PipeRows(&Given.L, 0);
    rows = &Given.L.List[0].PartialResourceList;
    switch (i) {
    case 1: rows->PartialDescriptors[8].u.Memory.Length -= 0x1000; break;
    case 2: rows->PartialDescriptors[8].u.Memory.Start.QuadPart += 0x1000; break;
    case 3: rows->Count--; break;                      /* a line is missing */
    case 4: LEVEL(&Given.L, 400); break;               /* one too many */
    case 5: rows->PartialDescriptors[12].Flags = CM_RESOURCE_INTERRUPT_LATCHED; break;
    case 6: rows->PartialDescriptors[9] = rows->PartialDescriptors[8]; break;
    case 7: rows->PartialDescriptors[10] = rows->PartialDescriptors[12]; break;
    case 8: PipeRows(&Given.L, 0); break;
    case 9: /* one block twice, everything else right */
      MEMORY(&Given.L, T.P[0].Block[DcpBlockFirmwareDart].Base, 0x4000);
      break;
    case 10: /* a block is missing */
      for (ULONG k = 9; k + 1 < rows->Count; k++)
        rows->PartialDescriptors[k] = rows->PartialDescriptors[k + 1];
      rows->Count--;
      break;
    case 11: { /* the lines stand behind the wrong block */
      const CM_PARTIAL_RESOURCE_DESCRIPTOR cpu = rows->PartialDescriptors[10];

      rows->PartialDescriptors[10] = rows->PartialDescriptors[11];
      rows->PartialDescriptors[11] = rows->PartialDescriptors[12];
      rows->PartialDescriptors[12] = cpu;
      break;
    }
    default: break;
    }
    CHECK(Start() == STATUS_SUCCESS && SeesOnlyPanel());
    CHECK(DexFilterResources(&table, &Given.L, (PCM_RESOURCE_LIST)(PVOID)copy,
                             sizeof(copy), &found));
    whole = DexPipeComplete(&table, &found, 0);
    CHECK(whole == (i == 0) && DexPipeComplete(&table, &found, 1));
    CHECK(found.Hidden == W.Hidden);
  }

  /* More rows than fit, or data of unknown length: as if we were not there. */
  for (int rows = 101; rows <= 102; rows++) {
    Begin();
    for (int i = 0; i < rows; i++)
      MEMORY(&Given.L, 0x500000000ull + i * 0x10000, 0x4000);
    PipeRows(&Given.L, 0);
    (void)Start();
    CHECK((Seen == &Given.L) == (rows == 102));
  }
  Begin();
  PanelRows(&Given.L);
  PipeRows(&Given.L, 0);
  Row(&Given.L, CmResourceTypeDeviceSpecific, 0, 0, 0);
  (void)Start();
  CHECK(Seen == &Given.L);

  printf("OK\n");
  return 0;
}
