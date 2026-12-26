/* SPDX-License-Identifier: MIT */
/*
 * Registration, and what stands between Windows and the panel's code.
 *
 * Without a table of display pipes in the firmware nothing here is ever called
 * again after DriverEntry.  With a table and the switch off only StartDevice is
 * taken, because the panel's code refuses resource rows it does not know.
 */
#include "display_ext.h"

#include <aux_klib.h>

#define DEX_MAX_STARTS 4u /* more adapters than one never start at a time */

static struct {
  BOOLEAN On;
  DCP_TABLE Table;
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

/* ---- resources ------------------------------------------------------------- */

_Use_decl_annotations_ BOOLEAN DexFilterResources(
    const DCP_TABLE *Table, const CM_RESOURCE_LIST *List,
    PCM_RESOURCE_LIST Copy, ULONG Bytes, DEX_RESOURCES *Found) {
  const ULONG pipes = Table->Header->PipeCount;
  const CM_PARTIAL_RESOURCE_LIST *in;
  CM_PARTIAL_RESOURCE_LIST *out;
  ULONG i, room, owner = pipes;
  uint32_t block = DcpBlockCount;

  RtlZeroMemory(Found, sizeof(*Found));
  if (List == NULL || List->Count != 1u ||
      Bytes < FIELD_OFFSET(CM_RESOURCE_LIST, List[0].PartialResourceList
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

  AdmissionRecordService(&G.Service, L"Wom1DisplayExtHidden", found.Hidden);
  return status;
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

/* DcpTableOk with Header NULL: the firmware has no such table. */
static DCP_TABLE_STATUS DexReadTable(VOID) {
  ULONG size = 0u, got = 0u;

  if (!NT_SUCCESS(AuxKlibInitialize()))
    return DcpTableOk;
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
    PUNICODE_STRING RegistryPath, DRIVER_INITIALIZATION_DATA *Initialization) {
  DCP_TABLE_STATUS status = DexReadTable();

  if (status == DcpTableOk && G.Table.Header == NULL)
    return;
  if (status != DcpTableOk) {
    AdmissionRecordService(RegistryPath, L"Wom1DisplayExtTable",
                           (ULONG)status);
    return;
  }
  if (RegistryPath->Length >= sizeof(G.ServiceBuffer))
    return;
  RtlCopyMemory(G.ServiceBuffer, RegistryPath->Buffer, RegistryPath->Length);
  G.Service.Buffer = G.ServiceBuffer;
  G.Service.Length = RegistryPath->Length;
  G.Service.MaximumLength = (USHORT)sizeof(G.ServiceBuffer);
  G.On = DexSwitch(RegistryPath);
  G.Panel = *Initialization;
  Initialization->DxgkDdiStartDevice = DexStartDeviceHidden;
}
