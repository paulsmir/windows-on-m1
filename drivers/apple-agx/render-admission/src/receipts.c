#include "render_admission.h"

#include "render_ddi_status.h"

/* Module lifetime, never reset while writers may be active. One supported
 * adapter; Object is the opaque first DDI argument, not necessarily a device.
 * SubmitCommandVirtual has no allocation argument: Allocation stays zero. */
static ADMISSION_DDI_STATUS_SLOT AdmissionDdiStatuses[ADMISSION_DDI_STATUS_SLOTS];
C_ASSERT(sizeof(ADMISSION_DDI_STATUS_SLOT) == 48);
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
static void AdmissionWriteDdiStatuses(ADMISSION_CONTEXT *Context);
#endif

BOOLEAN AdmissionRecordDdiStatus(ULONG Slot, NTSTATUS Status, ULONG Operation,
    ULONGLONG Allocation, ULONGLONG Object) {
  if (Slot >= ADMISSION_DDI_STATUS_SLOTS || NT_SUCCESS(Status)) return FALSE;
  return (BOOLEAN)AdmissionDdiStatusAccumulate(&AdmissionDdiStatuses[Slot],
      Status, (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart,
      Allocation, Object, Operation);
}

HANDLE AdmissionPagingStatusAllocation(const DXGKARG_BUILDPAGINGBUFFER *Args) {
  if (Args == NULL) return NULL;
  switch (Args->Operation) {
  case DXGK_OPERATION_TRANSFER: return Args->Transfer.hAllocation;
  case DXGK_OPERATION_FILL: return Args->Fill.hAllocation;
  case DXGK_OPERATION_DISCARD_CONTENT: return Args->DiscardContent.hAllocation;
  case DXGK_OPERATION_MAP_APERTURE_SEGMENT: return Args->MapApertureSegment.hAllocation;
  case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT: return Args->UnmapApertureSegment.hAllocation;
  case DXGK_OPERATION_SPECIAL_LOCK_TRANSFER: return Args->SpecialLockTransfer.hAllocation;
  case DXGK_OPERATION_VIRTUAL_TRANSFER: return Args->TransferVirtual.hAllocation;
  case DXGK_OPERATION_VIRTUAL_FILL: return Args->FillVirtual.hAllocation;
  case DXGK_OPERATION_UPDATE_PAGE_TABLE: return Args->UpdatePageTable.hAllocation;
  case DXGK_OPERATION_INIT_CONTEXT_RESOURCE: return Args->InitContextResource.hAllocation;
  case DXGK_OPERATION_NOTIFY_RESIDENCY: return Args->NotifyResidency.hAllocation;
  default: return NULL; /* No single allocation in the supported operation. */
  }
}

void AdmissionRecordPagingInternalStatus(ADMISSION_CONTEXT *Context,
    const DXGKARG_BUILDPAGINGBUFFER *Args, NTSTATUS Status) {
  ULONG operation = Args != NULL ? (ULONG)Args->Operation : MAXULONG;
  if (AdmissionRecordDdiStatus(112u + (operation < 15u ? operation : 15u),
      Status, operation, (ULONGLONG)(ULONG_PTR)AdmissionPagingStatusAllocation(Args),
      (ULONGLONG)(ULONG_PTR)Context))
    AdmissionQueueDdiStatus(Context);
}


#define ADMISSION_QUERY_RECEIPT_VERSION 1u
#define ADMISSION_DISPLAY_DDI_RECEIPT_VERSION 1u

C_ASSERT(sizeof(ADMISSION_SOURCE_ADDRESS_RECEIPT) == 128);
C_ASSERT(sizeof(ADMISSION_QUERY_INTERFACE_RECORD) == 32);
C_ASSERT(sizeof(ADMISSION_QUERY_INTERFACE_RECEIPT) == 536);
C_ASSERT(sizeof(ADMISSION_BRIGHTNESS_RECEIPT) == 112);
C_ASSERT(sizeof(ADMISSION_DISPLAY_POWER_EVENT) == 24);
C_ASSERT(sizeof(ADMISSION_DISPLAY_POWER_RECEIPT) == 872);
C_ASSERT(sizeof(ADMISSION_DWM_SOURCE_MAP_RECEIPT) == 136);
C_ASSERT(sizeof(ADMISSION_PRESENT_TRANSFER_RECEIPT) == 64);
C_ASSERT(sizeof(ADMISSION_QUEUE_INFO_RECEIPT) == 576);
C_ASSERT(sizeof(ADMISSION_QUEUE_FAULT_SNAPSHOT) == 184);
C_ASSERT(sizeof(ADMISSION_BUFFER_MANAGER_RECEIPT) == 396);
C_ASSERT(sizeof(ADMISSION_TA_PROGRESS_RECEIPT) == 920);
C_ASSERT(sizeof(ADMISSION_TA_RETIRE_RECEIPT) == 2236);
C_ASSERT(sizeof(ADMISSION_TA_TEMPORAL_SAMPLE) == 148);
C_ASSERT(sizeof(ADMISSION_TA_TEMPORAL_RECEIPT) == 312);
C_ASSERT(sizeof(ADMISSION_KTRACE_RECEIPT) == 928);
C_ASSERT(sizeof(ADMISSION_EVENT_DRAIN_RECEIPT) == 96);
C_ASSERT(sizeof(ADMISSION_TERMINAL_RECEIPT) == 368);
C_ASSERT(sizeof(ADMISSION_DYNAMIC_OUTPUT_SNAPSHOT) == 1096);
C_ASSERT(sizeof(ADMISSION_VISIBLE_PATTERN_RECEIPT) == 112);
C_ASSERT(sizeof(ADMISSION_VISIBLE_SCANOUT_RECEIPT) == 216);
C_ASSERT(sizeof(ADMISSION_VISIBLE_AGX_RECEIPT) == 248);
C_ASSERT(sizeof(ADMISSION_PRESENT_OPEN_ENDPOINT) == 64);

typedef struct _ADMISSION_PRESENT_OPEN_FAILURE_RECEIPT {
  ULONG Version, Bytes, Status, Flags, NumSrc, NumDst, PatchListSize;
  ULONG ContextFlags, Pid, Irql;
  ULONGLONG ContextToken, DeviceToken, AllocationListToken, DmaGpuVirtualAddress;
  ADMISSION_PRESENT_OPEN_ENDPOINT Source, Destination;
  ULONG RawCopyStatus, RawBytes;
  ULONG SourceMagicCopyStatus, SourceMagicBytes, SourceMagic;
  ULONG DestinationMagicCopyStatus, DestinationMagicBytes, DestinationMagic;
  UCHAR RawList[96];
} ADMISSION_PRESENT_OPEN_FAILURE_RECEIPT;
C_ASSERT(sizeof(ADMISSION_PRESENT_OPEN_FAILURE_RECEIPT) == 328);
static volatile LONG AdmissionPresentOpenFailureClaimed;

typedef struct _ADMISSION_PRESENT_RECEIPT {
  ULONG Version, Bytes, Branch, Status, Irql, DevicePresent, ArgsPresent, Flags;
  ULONG DmaSize, DmaPrivateSize, PatchListSize, Multipass, Color, SubrectCount;
  ULONG FlipInterval, NumSrc, NumDst, DriverPrivateSize;
  ULONG DmaBufferPresent, DmaPrivatePresent, AllocationInfoPresent;
  ULONG DriverPrivatePresent, SubrectPresent, DmaSegment;
  ULONGLONG DmaPhysical, DmaGpuVirtual;
  RECT SrcRect, DstRect, FirstSubrect;
} ADMISSION_PRESENT_RECEIPT;
C_ASSERT(sizeof(ADMISSION_PRESENT_RECEIPT) == 160);
static volatile LONG AdmissionPresentReceiptClaimed;

typedef struct _ADMISSION_TYPE1_RECEIPT {
  ULONG Version;
  ULONG Bytes;
  ULONG Type;
  ULONG Status;
  ULONG OutputBytes;
  ULONG CapturedBytes;
  DXGK_DRIVERCAPS Caps;
} ADMISSION_TYPE1_RECEIPT;

typedef struct _ADMISSION_DISPLAY_CAPS_RECEIPT {
  ULONG Version;
  ULONG Bytes;
  ULONG Type;
  ULONG Status;
  ULONG OutputBytes;
  ULONG CapturedBytes;
  DXGK_DISPLAY_DRIVERCAPS_EXTENSION Caps;
} ADMISSION_DISPLAY_CAPS_RECEIPT;

typedef struct _ADMISSION_WDDM_DEVICE_CAPS_RECEIPT {
  ULONG Version;
  ULONG Bytes;
  ULONG Type;
  ULONG Status;
  ULONG OutputBytes;
  ULONG CapturedBytes;
  DXGK_WDDMDEVICECAPS Caps;
} ADMISSION_WDDM_DEVICE_CAPS_RECEIPT;

typedef struct _ADMISSION_DISPLAY_DDI_RECEIPT {
  ULONG Version;
  ULONG Bytes;
  ULONG DdiId;
  ULONG Phase;
  ULONG Status;
  ULONG Reserved;
  ULONGLONG Time;
} ADMISSION_DISPLAY_DDI_RECEIPT;

static void WriteDword(HANDLE Key, PCWSTR Name, ULONG Value) {
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, Name);
  (void)ZwSetValueKey(Key, &name, 0, REG_DWORD, &Value, sizeof(Value));
}

static void WriteBinary(HANDLE Key, PCWSTR Name, const VOID *Value,
                        ULONG Bytes) {
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, Name);
  (void)ZwSetValueKey(Key, &name, 0, REG_BINARY, (PVOID)Value, Bytes);
}

static void WriteQword(HANDLE Key, PCWSTR Name, ULONGLONG Value) {
  UNICODE_STRING name;
  RtlInitUnicodeString(&name,Name);
  (void)ZwSetValueKey(Key,&name,0,REG_QWORD,&Value,sizeof(Value));
}

/* A5-D1 (receipt only): one record per DXGKQAITYPE_QUERYSEGMENT4 call, kept in
 * a ring of the last ADMISSION_A5_QS4_RING calls across device instances in
 * the device key (Wom1A5QuerySegment4).  Instance = the AddDevice stamp
 * (ADMISSION_CONTEXT.Win32BootGeneration), so a disable/enable cycle shows as
 * a new instance.  PASSIVE_LEVEL only; no behaviour change. */
#define ADMISSION_A5_QS4_RING 8u
#define ADMISSION_A5_QS4_SEGMENTS 3u
typedef struct _ADMISSION_A5_QS4_SEGMENT {
  ULONG SizeLo, SizeHi, CommitLimitLo, CommitLimitHi;
  ULONG BaseLo, BaseHi, CpuTranslatedLo, CpuTranslatedHi, Flags;
} ADMISSION_A5_QS4_SEGMENT;
typedef struct _ADMISSION_A5_QS4_ENTRY {
  ULONG CallIndex, Instance, Status, NbSegment;
  ULONG PagingBufferSegmentId, PagingBufferSize, PagingBufferPrivateDataSize;
  ULONG SegmentDescriptorStride;
  ADMISSION_A5_QS4_SEGMENT Segment[ADMISSION_A5_QS4_SEGMENTS];
} ADMISSION_A5_QS4_ENTRY;
typedef struct _ADMISSION_A5_QS4_RECEIPT {
  ULONG Version, EntryBytes, Count, Next;
  ADMISSION_A5_QS4_ENTRY Entry[ADMISSION_A5_QS4_RING];
} ADMISSION_A5_QS4_RECEIPT;
C_ASSERT(sizeof(ADMISSION_A5_QS4_SEGMENT) == 36u);
C_ASSERT(sizeof(ADMISSION_A5_QS4_ENTRY) == 32u + 3u * 36u);

static volatile LONG a5Qs4CallCount;

_Use_decl_annotations_ void AdmissionRecordQuerySegment4(
    PDEVICE_OBJECT DeviceObject, ULONG Instance,
    const DXGKARG_QUERYADAPTERINFO *Query, NTSTATUS Status) {
  ADMISSION_A5_QS4_RECEIPT *receipt;
  ADMISSION_A5_QS4_ENTRY *entry;
  KEY_VALUE_PARTIAL_INFORMATION *info;
  UNICODE_STRING name;
  ULONG bytes = 0u;
  ULONG infoBytes;
  ULONG index;
  ULONG segment;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Query == NULL ||
      Query->Type != DXGKQAITYPE_QUERYSEGMENT4 ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  infoBytes = (ULONG)(FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) +
                      sizeof(*receipt));
  info = (KEY_VALUE_PARTIAL_INFORMATION *)ExAllocatePool2(
      POOL_FLAG_PAGED, infoBytes, ADMISSION_POOL_TAG);
  receipt = (ADMISSION_A5_QS4_RECEIPT *)ExAllocatePool2(
      POOL_FLAG_PAGED, sizeof(*receipt), ADMISSION_POOL_TAG);
  if (info == NULL || receipt == NULL)
    goto out;
  RtlZeroMemory(receipt, sizeof(*receipt));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE | KEY_SET_VALUE, &key)))
    goto out;
  RtlInitUnicodeString(&name, L"Wom1A5QuerySegment4");
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                 info, infoBytes, &bytes)) &&
      info->Type == REG_BINARY && info->DataLength == sizeof(*receipt)) {
    RtlCopyMemory(receipt, info->Data, sizeof(*receipt));
    if (receipt->Version != 1u ||
        receipt->EntryBytes != sizeof(ADMISSION_A5_QS4_ENTRY) ||
        receipt->Next >= ADMISSION_A5_QS4_RING)
      RtlZeroMemory(receipt, sizeof(*receipt));
  }
  receipt->Version = 1u;
  receipt->EntryBytes = (ULONG)sizeof(ADMISSION_A5_QS4_ENTRY);
  index = receipt->Next;
  entry = &receipt->Entry[index];
  RtlZeroMemory(entry, sizeof(*entry));
  entry->CallIndex = (ULONG)InterlockedIncrement(&a5Qs4CallCount);
  entry->Instance = Instance;
  entry->Status = (ULONG)Status;
  if (Query->pOutputData != NULL &&
      Query->OutputDataSize >= sizeof(DXGK_QUERYSEGMENTOUT4)) {
    const DXGK_QUERYSEGMENTOUT4 *output =
        (const DXGK_QUERYSEGMENTOUT4 *)Query->pOutputData;
    entry->NbSegment = output->NbSegment;
    entry->PagingBufferSegmentId = output->PagingBufferSegmentId;
    entry->PagingBufferSize = output->PagingBufferSize;
    entry->PagingBufferPrivateDataSize = output->PagingBufferPrivateDataSize;
    entry->SegmentDescriptorStride = (ULONG)output->SegmentDescriptorStride;
    if (NT_SUCCESS(Status) && output->pSegmentDescriptor != NULL &&
        output->SegmentDescriptorStride >= sizeof(DXGK_SEGMENTDESCRIPTOR4)) {
      for (segment = 0u; segment < output->NbSegment &&
                         segment < ADMISSION_A5_QS4_SEGMENTS; ++segment) {
        const DXGK_SEGMENTDESCRIPTOR4 *d = (const DXGK_SEGMENTDESCRIPTOR4 *)(
            (const UCHAR *)output->pSegmentDescriptor +
            (SIZE_T)segment * output->SegmentDescriptorStride);
        ADMISSION_A5_QS4_SEGMENT *r = &entry->Segment[segment];
        ULONGLONG size = (ULONGLONG)d->Size;
        ULONGLONG commit = (ULONGLONG)d->CommitLimit;
        ULONGLONG base = (ULONGLONG)d->BaseAddress.QuadPart;
        ULONGLONG cpu = (ULONGLONG)d->CpuTranslatedAddress.QuadPart;
        r->SizeLo = (ULONG)size;
        r->SizeHi = (ULONG)(size >> 32);
        r->CommitLimitLo = (ULONG)commit;
        r->CommitLimitHi = (ULONG)(commit >> 32);
        r->BaseLo = (ULONG)base;
        r->BaseHi = (ULONG)(base >> 32);
        r->CpuTranslatedLo = (ULONG)cpu;
        r->CpuTranslatedHi = (ULONG)(cpu >> 32);
        r->Flags = d->Flags.Value;
      }
    }
  }
  receipt->Next = (index + 1u) % ADMISSION_A5_QS4_RING;
  if (receipt->Count < ADMISSION_A5_QS4_RING)
    receipt->Count++;
  WriteBinary(key, L"Wom1A5QuerySegment4", receipt, sizeof(*receipt));
  (void)ZwFlushKey(key);
out:
  if (key != NULL)
    ZwClose(key);
  if (receipt != NULL)
    ExFreePoolWithTag(receipt, ADMISSION_POOL_TAG);
  if (info != NULL)
    ExFreePoolWithTag(info, ADMISSION_POOL_TAG);
}

#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
static volatile LONG g1bAllocationInputCount;
static volatile LONG g1bDdiFailureCount;

_Use_decl_annotations_ void AdmissionRecordG1bDdiFailure(
    PDEVICE_OBJECT DeviceObject, ULONG DdiId, NTSTATUS Status) {
  static const PCWSTR names[16] = {
      L"Wom1G1bFailure00", L"Wom1G1bFailure01", L"Wom1G1bFailure02",
      L"Wom1G1bFailure03", L"Wom1G1bFailure04", L"Wom1G1bFailure05",
      L"Wom1G1bFailure06", L"Wom1G1bFailure07", L"Wom1G1bFailure08",
      L"Wom1G1bFailure09", L"Wom1G1bFailure10", L"Wom1G1bFailure11",
      L"Wom1G1bFailure12", L"Wom1G1bFailure13", L"Wom1G1bFailure14",
      L"Wom1G1bFailure15"};
  struct { ULONG Sequence, DdiId, Status, Reserved; } receipt;
  LONG index;
  HANDLE key = NULL;
  if (NT_SUCCESS(Status) || DeviceObject == NULL)
    return;
  index = InterlockedIncrement(&g1bDdiFailureCount) - 1;
  if (index < 0 || index >= 16 ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  receipt.Sequence = (ULONG)index + 1u;
  receipt.DdiId = DdiId;
  receipt.Status = (ULONG)Status;
  receipt.Reserved = 0u;
  WriteBinary(key, names[index], &receipt, sizeof(receipt));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG1bAllocationInput(
    PDEVICE_OBJECT DeviceObject, USHORT MinimumPageSize,
    USHORT RecommendedPageSize) {
  static const PCWSTR names[16] = {
      L"Wom1G1bInput00", L"Wom1G1bInput01", L"Wom1G1bInput02",
      L"Wom1G1bInput03", L"Wom1G1bInput04", L"Wom1G1bInput05",
      L"Wom1G1bInput06", L"Wom1G1bInput07", L"Wom1G1bInput08",
      L"Wom1G1bInput09", L"Wom1G1bInput10", L"Wom1G1bInput11",
      L"Wom1G1bInput12", L"Wom1G1bInput13", L"Wom1G1bInput14",
      L"Wom1G1bInput15"};
  LONG index = InterlockedIncrement(&g1bAllocationInputCount) - 1;
  HANDLE key = NULL;
  if (DeviceObject == NULL || index < 0 || index >= 16 ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, names[index],
             ((ULONG)RecommendedPageSize << 16) | MinimumPageSize);
  ZwClose(key);
}
#endif

#if defined(APPLE_AGX_VISIBLE_SCANOUT_QUALIFICATION)
_Use_decl_annotations_ VOID AdmissionRecordVisibleScanout(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_VISIBLE_SCANOUT_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_VISIBLE_SCANOUT_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1VisibleScanoutReceipt", Receipt, sizeof(*Receipt));
    (void)ZwFlushKey(key);
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1VisibleScanoutReceipt", Receipt, sizeof(*Receipt));
    (void)ZwFlushKey(key);
    ZwClose(key);
  }
}
#endif

#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
_Use_decl_annotations_ VOID AdmissionRecordVisibleAgx(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_VISIBLE_AGX_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_VISIBLE_AGX_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1VisibleAgxReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}
#endif

static VOID AdmissionWriteEventDrain(
    HANDLE Key, const ADMISSION_EVENT_DRAIN_RECEIPT *Receipt) {
  WriteBinary(Key, L"Wom1EventDrainReceipt", Receipt, sizeof(*Receipt));
}

_Use_decl_annotations_ VOID AdmissionRecordEventDrain(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_EVENT_DRAIN_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_EVENT_DRAIN_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    AdmissionWriteEventDrain(key, Receipt);
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    AdmissionWriteEventDrain(key, Receipt);
    ZwClose(key);
  }
}

#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)

_Use_decl_annotations_ VOID AdmissionRecordTerminalReceipt(
    ADMISSION_CONTEXT *Context, const ADMISSION_TERMINAL_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_TERMINAL_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      !(Receipt->ValidMask & ADMISSION_TERMINAL_VALID_EXIT) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1TerminalReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1TerminalReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordOutputTerminalSnapshot(
    ADMISSION_CONTEXT *Context, const ADMISSION_TERMINAL_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_TERMINAL_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      (Receipt->ValidMask & (ADMISSION_TERMINAL_VALID_TERMINAL |
                             ADMISSION_TERMINAL_VALID_OUTPUT)) !=
          (ADMISSION_TERMINAL_VALID_TERMINAL |
           ADMISSION_TERMINAL_VALID_OUTPUT) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1OutputTerminalSnapshot", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(
      &servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1OutputTerminalSnapshot", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordDynamicOutputSnapshot(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_DYNAMIC_OUTPUT_SNAPSHOT *Snapshot) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Snapshot == NULL ||
      Snapshot->Version != ADMISSION_DYNAMIC_OUTPUT_SNAPSHOT_VERSION ||
      Snapshot->Bytes != sizeof(*Snapshot) || Snapshot->Valid != 1u ||
      Snapshot->Fence == 0u || Snapshot->Generation == 0u ||
      Snapshot->DataBytes != ADMISSION_DYNAMIC_OUTPUT_SNAPSHOT_CAPACITY ||
      Snapshot->Status != 0u || Snapshot->Reserved != 0u ||
      Snapshot->ExpectedLayout != AdmissionDynamicOutputLayoutAgxTiled64 ||
      Snapshot->ExpectedForegroundColor == 0u ||
      Snapshot->VerificationValid == 0u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1DynamicOutputSnapshot", Snapshot,
                sizeof(*Snapshot));
    ZwClose(key);
  }
  RtlInitUnicodeString(
      &servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1DynamicOutputSnapshot", Snapshot,
                sizeof(*Snapshot));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordDynamicGraph(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_DYNAMIC_GRAPH_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL || Receipt->Version != 1u ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Valid != 1u ||
      Receipt->Fence == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1DynamicGraphReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(
      &servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1DynamicGraphReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordNativeGraph(
    ADMISSION_CONTEXT *Context, const ADMISSION_NATIVE_GRAPH_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL || Receipt->Version != 1u ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Valid != 1u ||
      !Receipt->Fence || !Receipt->Generation || !Receipt->CommandHash ||
      Receipt->CandidateBuild != APPLE_AGX_VERSION_BUILD ||
      Receipt->BootGeneration != Context->Win32BootGeneration ||
      Receipt->ReadbackAvailable > 1u ||
      (Receipt->ReadbackAvailable && (!Receipt->SnapshotGeneration ||
          !Receipt->ReadbackFnv1a || Receipt->ReadbackBytes != Receipt->RenderTargetBytes ||
          Receipt->ReadbackBytes > sizeof(Receipt->ReadbackData))) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL && NT_SUCCESS(IoOpenDeviceRegistryKey(
      Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1NativeGraphReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes,&servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,NULL,NULL);
  if (NT_SUCCESS(ZwOpenKey(&key,KEY_SET_VALUE,&attributes))) {
    WriteBinary(key,L"Wom1NativeGraphReceipt",Receipt,sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordDynamicStore(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_DYNAMIC_STORE_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_DYNAMIC_STORE_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Valid != 1u ||
      Receipt->Fence == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1DynamicStoreReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(
      &servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1DynamicStoreReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
}

static VOID AdmissionWritePreSubmitHeartbeat(
    HANDLE Key, APPLE_AGX_RTKIT_SESSION_RESULT Result,
    const APPLE_AGX_RTKIT_SESSION *Session) {
  WriteDword(Key, L"Wom1PreSubmitHeartbeatResult", (ULONG)Result);
  WriteDword(Key, L"Wom1PreSubmitHeartbeatRxCount", Session->ReceivedCount);
  WriteDword(Key, L"Wom1PreSubmitHeartbeatRxEndpoint", Session->LastRxEndpoint);
  WriteQword(Key, L"Wom1PreSubmitHeartbeatRxPayload", Session->LastRxPayload);
}

_Use_decl_annotations_ VOID AdmissionRecordPreSubmitHeartbeat(
    ADMISSION_CONTEXT *Context, APPLE_AGX_RTKIT_SESSION_RESULT Result,
    const APPLE_AGX_RTKIT_SESSION *Session) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Session == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    AdmissionWritePreSubmitHeartbeat(key, Result, Session);
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    AdmissionWritePreSubmitHeartbeat(key, Result, Session);
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordQueueSubmission(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_QUEUE_SUBMISSION_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_QUEUE_SUBMISSION_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1QueueSubmissionReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1QueueSubmissionReceipt", Receipt,
                sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordQueueInfo(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_QUEUE_INFO_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_QUEUE_INFO_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1QueueInfoReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1QueueInfoReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordBufferManager(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_BUFFER_MANAGER_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_BUFFER_MANAGER_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1BufferManagerReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1BufferManagerReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordTaProgress(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_TA_PROGRESS_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_TA_PROGRESS_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1TaProgressReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1TaProgressReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordTaRetire(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_TA_RETIRE_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_TA_RETIRE_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1TaRetireReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1TaRetireReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordTaTemporal(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_TA_TEMPORAL_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_TA_TEMPORAL_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->SampleCount == 0u ||
      Receipt->SampleCount > ADMISSION_TA_TEMPORAL_SAMPLE_COUNT ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1TaTemporalReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1TaTemporalReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordKTrace(
    ADMISSION_CONTEXT *Context, const ADMISSION_KTRACE_RECEIPT *Receipt) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Receipt == NULL ||
      Receipt->Version != ADMISSION_KTRACE_RECEIPT_VERSION ||
      Receipt->Bytes != sizeof(*Receipt) || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1KTraceReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1KTraceReceipt", Receipt, sizeof(*Receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordQueueFaultSnapshot(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_QUEUE_FAULT_SNAPSHOT *Snapshot) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Snapshot == NULL ||
      Snapshot->Version != ADMISSION_QUEUE_FAULT_SNAPSHOT_VERSION ||
      Snapshot->Bytes != sizeof(*Snapshot) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1QueueFaultSnapshot", Snapshot,
                sizeof(*Snapshot));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1QueueFaultSnapshot", Snapshot,
                sizeof(*Snapshot));
    ZwClose(key);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordComputeIdentityDiagnostic(
    ADMISSION_CONTEXT *Context,
    const APPLE_AGX_G13_COMPUTE_IDENTITY_DIAGNOSTIC *Diagnostic) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Context == NULL || Diagnostic == NULL ||
      (!Diagnostic->Build.Valid && !Diagnostic->RunTa.Valid) ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1ComputeIdentityDiagnostic", Diagnostic,
                sizeof(*Diagnostic));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1ComputeIdentityDiagnostic", Diagnostic,
                sizeof(*Diagnostic));
    ZwClose(key);
  }
}


#endif


/* At most 32 process-owned values per driver lifetime. A process never evicts
 * another process: DWM cannot overwrite the one-shot client's receipt. Multiple
 * calls in one process retain only its last observation, not a complete trace. */
_Use_decl_annotations_ VOID AdmissionRecordUmdRenderGuard(
    ADMISSION_CONTEXT *Context, const ULONG *Snapshot,
    ULONG Guard, NTSTATUS Status) {
  static volatile LONG processIds[32];
  HANDLE key = NULL;
  ULONG receipt[16], slot;
  WCHAR valueName[40];
  UNICODE_STRING servicePath;
  OBJECT_ATTRIBUTES attributes;
  if (Snapshot == NULL || Snapshot[3] == 0u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  for (slot = 0u; slot < ARRAYSIZE(processIds); ++slot) {
    LONG owner = InterlockedCompareExchange(&processIds[slot],
        (LONG)Snapshot[3], 0);
    if (owner == 0 || (ULONG)owner == Snapshot[3]) break;
  }
  if (slot == ARRAYSIZE(processIds)) return;
  RtlCopyMemory(receipt, Snapshot, sizeof(receipt));
  receipt[5] = Guard;
  receipt[6] = (ULONG)Status;
  if (!NT_SUCCESS(RtlStringCchPrintfW(valueName, ARRAYSIZE(valueName),
                                     L"Wom1UmdRenderSlot%02u", slot)))
    return;
  if (Context != NULL && Context->PhysicalDeviceObject != NULL &&
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key)))
    key = NULL;
  if (key != NULL) {
    WriteBinary(key, valueName, receipt, sizeof(receipt));
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    WriteDword(key, L"Wom1UmdRenderGuard", Guard);
    WriteDword(key, L"Wom1UmdRenderStatus", (ULONG)Status);
#endif
    ZwClose(key);
  }
  key = NULL;
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (!NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) return;
  WriteBinary(key, valueName, receipt, sizeof(receipt));
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  WriteDword(key, L"Wom1UmdRenderGuard", Guard);
  WriteDword(key, L"Wom1UmdRenderStatus", (ULONG)Status);
#endif
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordContext0Inventory(
    ADMISSION_CONTEXT *Context, ULONG Stage, ULONG Result,
    const APPLE_AGX_CONTEXT0_BROKER *Journal) {
  HANDLE key=NULL; LARGE_INTEGER time;
  if(!Context || !Journal || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  WriteDword(key,L"Wom1Context0Stage",Stage);
  WriteDword(key,L"Wom1Context0Result",Result);
  WriteDword(key,L"Wom1Context0Mapped",Journal->Mapped);
  WriteDword(key,L"Wom1Context0Verified",Journal->Verified);
  WriteDword(key,L"Wom1Context0Retired",Journal->Retired);
  WriteDword(key,L"Wom1Context0Absent",Journal->Absent);
  WriteDword(key,L"Wom1Context0LiveCount",Journal->Count);
  WriteDword(key,L"Wom1Context0Uncertain",Journal->Uncertain);
  WriteDword(key,L"Wom1Context0FailedRange",Journal->FailedRange);
  WriteDword(key,L"Wom1Context0LastOperation",Journal->LastOperation);
  WriteQword(key,L"Wom1Context0Root",Journal->Root);
  WriteQword(key,L"Wom1Context0Epoch",Journal->Epoch);
  if(Stage==1) {
    WriteQword(key,L"Wom1Context0MapTime",time.QuadPart);
    WriteDword(key,L"Wom1Context0MapResult",Result);
    WriteDword(key,L"Wom1Context0LeafRecordBytes",sizeof(Journal->Leaves[0]));
    if(Journal->Count<=APPLE_AGX_CONTEXT0_MAX_LEAVES)
      WriteBinary(key,L"Wom1Context0MapInventory",Journal->Leaves,
          Journal->Count*sizeof(Journal->Leaves[0]));
    WriteBinary(key,L"Wom1Context0MapReply",&Journal->LastResponse,sizeof(Journal->LastResponse));
  } else if(Stage==2) {
    WriteQword(key,L"Wom1Context0ManagementTime",time.QuadPart);
    WriteDword(key,L"Wom1Context0ManagementVerifyResult",Result);
    WriteBinary(key,L"Wom1Context0ManagementReply",&Journal->LastResponse,sizeof(Journal->LastResponse));
  } else if(Stage==3) {
    WriteQword(key,L"Wom1Context0RetireTime",time.QuadPart);
    WriteDword(key,L"Wom1Context0RetireResult",Result);
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordFirmwareIo(
    ADMISSION_CONTEXT *Context,ULONG Result,const AGX_FW_IO_MANIFEST *Manifest) {
  HANDLE key=NULL; LARGE_INTEGER time;
  if(!Context || !Manifest || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  WriteDword(key,L"Wom1FirmwareIoResult",Result);
  WriteQword(key,L"Wom1FirmwareIoTime",time.QuadPart);
  WriteBinary(key,L"Wom1FirmwareIoManifest",Manifest,sizeof(*Manifest));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordHwdataProfile(
    ADMISSION_CONTEXT *Context,ULONG Result,const AGX_HWDATA_RECEIPT *Receipt) {
  HANDLE key=NULL; LARGE_INTEGER time;
  if(!Context || !Receipt || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  WriteDword(key,L"Wom1HwdataProfileResult",Result);
  WriteQword(key,L"Wom1HwdataProfileTime",time.QuadPart);
  WriteBinary(key,L"Wom1HwdataProfileReceipt",Receipt,sizeof(*Receipt));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordFirmwareQualification(
    ADMISSION_CONTEXT *Context,ULONG StartResult,ULONG StartReturn,ULONG CompletedMask,ULONG CleanupResult) {
  HANDLE key=NULL;
  if(!Context || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  WriteDword(key,L"Wom1FirmwareQualificationStartResult",StartResult);
  WriteDword(key,L"Wom1FirmwareQualificationStartReturn",StartReturn);
  WriteDword(key,L"Wom1FirmwareQualificationCompletedMask",CompletedMask);
  WriteDword(key,L"Wom1FirmwareQualificationCleanupResult",CleanupResult);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordBackendQualification(
    ADMISSION_CONTEXT *Context,ULONG Stage,ULONG Result,ULONG Phase,ULONG Flags,
    ULONGLONG ArenaGpu,ULONG ArenaBytes) {
  HANDLE key=NULL;LARGE_INTEGER time;
  if(!Context || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  if(Stage==1) {
    WriteDword(key,L"Wom1BackendQualificationResult",Result);
    WriteDword(key,L"Wom1BackendQualificationPhase",Phase);
    WriteDword(key,L"Wom1BackendQualificationFlags",Flags);
    WriteQword(key,L"Wom1BackendQualificationArenaGpu",ArenaGpu);
    WriteDword(key,L"Wom1BackendQualificationArenaBytes",ArenaBytes);
    WriteQword(key,L"Wom1BackendQualificationTime",time.QuadPart);
  } else if(Stage==2) {
    WriteDword(key,L"Wom1BackendQualificationCleanupStatus",Result);
    WriteDword(key,L"Wom1BackendQualificationFinalPhase",Phase);
    WriteDword(key,L"Wom1BackendQualificationFinalFlags",Flags);
    WriteQword(key,L"Wom1BackendQualificationCleanupTime",time.QuadPart);
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordDeviceControl(
    ADMISSION_CONTEXT *Context,ULONG Idle,ULONG Result,ULONG ReadPointer,
    ULONG WritePointer,ULONG Expected) {
  HANDLE key=NULL; LARGE_INTEGER time;
  if(!Context || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  WriteDword(key,Idle?L"Wom1DcIdleResult":L"Wom1DcInitResult",Result);
  WriteDword(key,Idle?L"Wom1DcIdleRead":L"Wom1DcInitRead",ReadPointer);
  WriteDword(key,Idle?L"Wom1DcIdleWrite":L"Wom1DcInitWrite",WritePointer);
  WriteDword(key,Idle?L"Wom1DcIdleExpected":L"Wom1DcInitExpected",Expected);
  WriteQword(key,Idle?L"Wom1DcIdleTime":L"Wom1DcInitTime",time.QuadPart);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordEndpoint(
    ADMISSION_CONTEXT *Context, ULONG Endpoint, ULONG Success) {
  HANDLE key=NULL; LARGE_INTEGER time;
  if(!Context || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  KeQuerySystemTimePrecise(&time);
  if(Endpoint==0x20) {
    WriteDword(key,L"Wom1Endpoint20Started",Success);
    WriteQword(key,L"Wom1Endpoint20Time",time.QuadPart);
  } else if(Endpoint==0x21) {
    WriteDword(key,L"Wom1Endpoint21Started",Success);
    WriteQword(key,L"Wom1Endpoint21Time",time.QuadPart);
  } else if(!Endpoint) {
    WriteDword(key,L"Wom1EndpointQualificationStop",Success);
    WriteQword(key,L"Wom1EndpointStopTime",time.QuadPart);
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordService(
    PUNICODE_STRING RegistryPath, PCWSTR Name, ULONG Value) {
  OBJECT_ATTRIBUTES attributes;
  HANDLE key = NULL;
  InitializeObjectAttributes(&attributes, RegistryPath,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL,
                             NULL);
  if (!NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes)))
    return;
  WriteDword(key, Name, Value);
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordDevice(
    PDEVICE_OBJECT DeviceObject, ADMISSION_RECEIPT Receipt, NTSTATUS Status) {
  HANDLE key = NULL;
  if (DeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1CleanReceipt", (ULONG)Receipt);
  WriteDword(key, L"Wom1CleanStatus", (ULONG)Status);
  if (Receipt == AdmissionReceiptAddEntered ||
      Receipt == AdmissionReceiptStartEntered)
    (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaArmGate(
    ADMISSION_CONTEXT *Context, ULONG Phase, NTSTATUS Status,
    ULONGLONG HypercallResult) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1GpuvaArmPhase", Phase);
  WriteDword(key, L"Wom1GpuvaArmBuild", APPLE_AGX_VERSION_BUILD);
  WriteDword(key, L"Wom1GpuvaArmStatus", (ULONG)Status);
  WriteDword(key, L"Wom1GpuvaArmGeneration", Context->Win32BootGeneration);
  WriteQword(key, L"Wom1GpuvaArmHypercall", HypercallResult);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordStartStage(
    ADMISSION_CONTEXT *Context, ADMISSION_START_STAGE Stage,
    NTSTATUS Status) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1StartStage", (ULONG)Stage);
  WriteDword(key, L"Wom1StartStatus", (ULONG)Status);
  if (Stage == AdmissionStartEntered)
    (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_RESOURCE_ENTRY {
  ULONG Type, ShareDisposition, Flags, Length;
  ULONGLONG Address;
  ULONG Vector, Reserved;
} ADMISSION_RESOURCE_ENTRY;

typedef struct _ADMISSION_RESOURCE_LIST_RECEIPT {
  ULONG Version, Bytes, FullCount, PartialCount, CapturedCount, Truncated;
  ADMISSION_RESOURCE_ENTRY Entries[32];
} ADMISSION_RESOURCE_LIST_RECEIPT;

static void AdmissionFillTranslatedResources(
    PCM_RESOURCE_LIST Resources, ADMISSION_RESOURCE_LIST_RECEIPT *Receipt) {
  ULONG full_index;
  RtlZeroMemory(Receipt, sizeof(*Receipt));
  Receipt->Version = 1u;
  Receipt->Bytes = sizeof(*Receipt);
  if (Resources == NULL)
    return;
  Receipt->FullCount = Resources->Count;
  for (full_index = 0u; full_index < Resources->Count; ++full_index) {
    PCM_FULL_RESOURCE_DESCRIPTOR full = &Resources->List[full_index];
    ULONG partial_index;
    for (partial_index = 0u;
         partial_index < full->PartialResourceList.Count; ++partial_index) {
      PCM_PARTIAL_RESOURCE_DESCRIPTOR descriptor =
          &full->PartialResourceList.PartialDescriptors[partial_index];
      ADMISSION_RESOURCE_ENTRY *entry;
      ++Receipt->PartialCount;
      if (Receipt->CapturedCount == RTL_NUMBER_OF(Receipt->Entries)) {
        Receipt->Truncated = 1u;
        continue;
      }
      entry = &Receipt->Entries[Receipt->CapturedCount++];
      entry->Type = descriptor->Type;
      entry->ShareDisposition = descriptor->ShareDisposition;
      entry->Flags = descriptor->Flags;
      if (descriptor->Type == CmResourceTypeMemory) {
        entry->Address = (ULONGLONG)descriptor->u.Memory.Start.QuadPart;
        entry->Length = descriptor->u.Memory.Length;
      } else if (descriptor->Type == CmResourceTypeInterrupt) {
        entry->Vector = descriptor->u.Interrupt.Vector;
      }
    }
  }
}

_Use_decl_annotations_ void AdmissionRecordTranslatedResources(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_RESOURCE_LIST_RECEIPT receipt;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL)
    return;
  AdmissionFillTranslatedResources(
      Context->DeviceInformation.TranslatedResourceList, &receipt);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1TranslatedResources", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_POST_DISPLAY_RECEIPT {
  ULONG Version, Bytes, AcquireStatus, Route, DecisionStatus;
  ULONG Width, Height, Pitch, ColorFormat, TargetId, AcpiId;
  ULONGLONG PhysicalAddress;
} ADMISSION_POST_DISPLAY_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordPostDisplay(
    ADMISSION_CONTEXT *Context, NTSTATUS AcquireStatus,
    APPLE_AGX_POST_DISPLAY_ROUTE Route, NTSTATUS DecisionStatus) {
  ADMISSION_POST_DISPLAY_RECEIPT receipt;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.AcquireStatus = (ULONG)AcquireStatus;
  receipt.Route = (ULONG)Route;
  receipt.DecisionStatus = (ULONG)DecisionStatus;
  receipt.Width = Context->PostDisplayInformation.Width;
  receipt.Height = Context->PostDisplayInformation.Height;
  receipt.Pitch = Context->PostDisplayInformation.Pitch;
  receipt.ColorFormat = (ULONG)Context->PostDisplayInformation.ColorFormat;
  receipt.TargetId = Context->PostDisplayInformation.TargetId;
  receipt.AcpiId = Context->PostDisplayInformation.AcpiId;
  receipt.PhysicalAddress =
      (ULONGLONG)Context->PostDisplayInformation.PhysicAddress.QuadPart;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1PostDisplayRoute", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordMemoryStartFailure(
    ADMISSION_CONTEXT *Context, ULONG Substage, NTSTATUS Status,
    ULONGLONG RequestedBytes, ULONG OperationResult,
    LONG OutstandingAllocations, ULONG PhysicalStep,
    NTSTATUS PhysicalStatus, ULONGLONG PhysicalBytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1MemoryStartStage", Substage);
  WriteDword(key, L"Wom1MemoryStartStatus", (ULONG)Status);
  WriteQword(key, L"Wom1MemoryRequestedBytes", RequestedBytes);
  WriteDword(key, L"Wom1MemoryOperationResult", OperationResult);
  WriteDword(key, L"Wom1MemoryOutstandingAllocations",
             (ULONG)OutstandingAllocations);
  WriteDword(key, L"Wom1PhysicalAllocateStep", PhysicalStep);
  WriteDword(key, L"Wom1PhysicalAllocateStatus", (ULONG)PhysicalStatus);
  WriteQword(key, L"Wom1PhysicalAllocateBytes", PhysicalBytes);
  ZwClose(key);
}

_Use_decl_annotations_ NTSTATUS AdmissionRecordLocalReserve(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_PHYSICAL_ALLOCATION *Allocation) {
  struct {
    ULONG Version;
    ULONG Bytes;
    ULONG Owner;
    ULONG Status;
    ULONGLONG GuestIpa;
    ULONGLONG HostPa;
    ULONGLONG LocalBytes;
  } receipt;
  UNICODE_STRING name;
  HANDLE key = NULL;
  NTSTATUS status;

  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Allocation == NULL || !Allocation->BorrowedFirmwareReserve ||
      Allocation->CpuBase == NULL)
    return STATUS_INVALID_PARAMETER;
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Owner = 1u; /* Firmware-reserved pages, KMD-borrowed CPU view. */
  receipt.Status = STATUS_SUCCESS;
  receipt.GuestIpa = Allocation->GuestIpaBase;
  receipt.HostPa = Allocation->HostPhysicalBase;
  receipt.LocalBytes = Allocation->Size;
  status = IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                   PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE,
                                   &key);
  if (!NT_SUCCESS(status))
    return status;
  RtlInitUnicodeString(&name, L"Wom1LocalReserve");
  status = ZwSetValueKey(key, &name, 0, REG_BINARY, &receipt,
                         sizeof(receipt));
  if (NT_SUCCESS(status))
    status = ZwFlushKey(key);
  ZwClose(key);
  return status;
}

_Use_decl_annotations_ void AdmissionRecordMemoryStop(
    ADMISSION_CONTEXT *Context, NTSTATUS Status,
    LONG OutstandingBefore, LONG OutstandingAfter) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1MemoryStopStatus", (ULONG)Status);
  WriteDword(key, L"Wom1MemoryStopOutstandingBefore",
             (ULONG)OutstandingBefore);
  WriteDword(key, L"Wom1MemoryStopOutstandingAfter",
             (ULONG)OutstandingAfter);
  ZwClose(key);
}

#if defined(APPLE_AGX_GPUVA_B1_QUALIFICATION)
_Use_decl_annotations_ void AdmissionRecordB1Retirement(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_B1_RETIREMENT_RECEIPT *Receipt) {
  static const PCWSTR names[2u * AdmissionB1RetireStepCount] = {
      L"Wom1B1Retire00", L"Wom1B1Retire01", L"Wom1B1Retire02",
      L"Wom1B1Retire03", L"Wom1B1Retire04", L"Wom1B1Retire05",
      L"Wom1B1Retire06", L"Wom1B1Retire07", L"Wom1B1Retire08",
      L"Wom1B1Retire09", L"Wom1B1Retire10", L"Wom1B1Retire11",
      L"Wom1B1Retire12", L"Wom1B1Retire13", L"Wom1B1Retire14",
      L"Wom1B1Retire15", L"Wom1B1Retire16", L"Wom1B1Retire17"};
  HANDLE key = NULL;
  ULONG index;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL || Receipt->Version != 1u ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Owner >= 2u ||
      Receipt->Step >= AdmissionB1RetireStepCount ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  index = Receipt->Owner * AdmissionB1RetireStepCount + Receipt->Step;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, names[index], Receipt, sizeof(*Receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordB1Cleanup(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_B1_CLEANUP_RECEIPT *Receipt) {
  HANDLE key = NULL;
  WCHAR name[32];
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL || Receipt->Version != 1u ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Step > 15u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(RtlStringCchPrintfW(name, RTL_NUMBER_OF(name),
                                      L"Wom1B1Cleanup%02u", Receipt->Step)) ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, name, Receipt, sizeof(*Receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordB1Context0Hash(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_B1_CONTEXT0_HASH_RECEIPT *Receipt) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL || Receipt->Version != 1u ||
      Receipt->Bytes != sizeof(*Receipt) || Receipt->Phase > 1u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, Receipt->Phase == 0u ? L"Wom1B1Context0HashBefore" :
      L"Wom1B1Context0HashAfter", Receipt, sizeof(*Receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordB1Qualification(
    ADMISSION_CONTEXT *Context, ULONG Stage, NTSTATUS Status,
    NTSTATUS FirstFailure, ULONG Precheck, ULONG ProbeStatus,
    ULONGLONG ProbeEpoch,
    ULONG CompletedJobs, ULONG BrokerStatus, ULONG CleanupStatus,
    ULONG OutputPixelA, ULONG OutputPixelB) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1B1Stage", Stage);
  WriteDword(key, L"Wom1B1Status", (ULONG)Status);
  WriteDword(key, L"Wom1B1FirstFailureStatus", (ULONG)FirstFailure);
  WriteDword(key, L"Wom1B1Precheck", Precheck);
  WriteDword(key, L"Wom1B1ProbeStatus", ProbeStatus);
  WriteQword(key, L"Wom1B1ProbeEpoch", ProbeEpoch);
  WriteDword(key, L"Wom1B1CompletedJobs", CompletedJobs);
  WriteDword(key, L"Wom1B1BrokerStatus", BrokerStatus);
  WriteDword(key, L"Wom1B1CleanupStatus", CleanupStatus);
  WriteDword(key, L"Wom1B1OutputPixelA", OutputPixelA);
  WriteDword(key, L"Wom1B1OutputPixelB", OutputPixelB);
  (void)ZwFlushKey(key);
  ZwClose(key);
}
#endif

_Use_decl_annotations_ void AdmissionRecordPlatformStage(
    ADMISSION_CONTEXT *Context, ADMISSION_PLATFORM_STAGE Stage,
    NTSTATUS Status) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1PlatformStage", (ULONG)Stage);
  WriteDword(key, L"Wom1PlatformStatus", (ULONG)Status);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordBackendStartResult(
    ADMISSION_CONTEXT *Context, APPLE_AGX_BACKEND_RUNTIME_RESULT Result) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1BackendStartResult", (ULONG)Result);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordProviderBootstrap(
    ADMISSION_CONTEXT *Context, ULONG Phase, UCHAR Success, ULONG State) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1ProviderBootPhase", Phase);
  WriteDword(key, L"Wom1ProviderBootSucceeded", Success);
  WriteDword(key, L"Wom1ProviderBootOwnedState", State);
  if (Phase == APPLE_AGX_PROVIDER_BOOT_CLEANUP)
    WriteDword(key, L"Wom1ProviderBootCleanupSucceeded", Success);
  else if (!Success)
    WriteDword(key, L"Wom1ProviderBootFailurePhase", Phase);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordFirmwarePhase(
    ADMISSION_CONTEXT *Context, APPLE_AGX_FIRMWARE_PHASE Phase,
    APPLE_AGX_FIRMWARE_RESULT Result, ULONG CompletedMask) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1FirmwarePhase", (ULONG)Phase);
  WriteDword(key, L"Wom1FirmwareResult", (ULONG)Result);
  WriteDword(key, L"Wom1FirmwareCompletedMask", CompletedMask);
  if (Phase == AppleAgxFirmwareFailed) {
    WriteDword(key, L"Wom1FirmwareFailureResult", (ULONG)Result);
    WriteDword(key, L"Wom1FirmwareFailureMask", CompletedMask);
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordFirmwarePowerOn(
    ADMISSION_CONTEXT *Context, BOOLEAN Acquired, ULONG State, ULONG Result,
    ULONGLONG ReceiptSequence) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1FirmwarePowerAcquire", Acquired ? 1u : 0u);
  WriteDword(key, L"Wom1FirmwarePowerState", State);
  WriteDword(key, L"Wom1FirmwarePowerResult", Result);
  {
    UNICODE_STRING name;
    RtlInitUnicodeString(&name, L"Wom1FirmwarePowerReceiptSequence");
    (void)ZwSetValueKey(key, &name, 0, REG_QWORD, &ReceiptSequence,
                        sizeof(ReceiptSequence));
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordRetainedTrace(
    ADMISSION_CONTEXT *Context, const VOID *Data, ULONG Bytes) {
  HANDLE key = NULL;
  if (!Context || !Data || Bytes > 1024 || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  WriteBinary(key,L"Wom1RetainedManagementTrace",Data,Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordRetainedRoot(
    ADMISSION_CONTEXT *Context, ULONG Operation, const AGX_RR_RESPONSE *Response) {
  static const PCWSTR names[] = {L"Wom1RetainedInvalid", L"Wom1RetainedPrepare",
      L"Wom1RetainedActivate",L"Wom1RetainedMap",L"Wom1RetainedUnmap",
      L"Wom1RetainedQuery",L"Wom1RetainedClose"};
  HANDLE key = NULL;
  if (!Context || !Response || Operation >= RTL_NUMBER_OF(names) ||
      !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  WriteDword(key,L"Wom1RetainedLastOperation",Operation);
  WriteDword(key,L"Wom1RetainedLastStatus",Response->Status);
  WriteBinary(key,names[Operation],Response,sizeof(*Response));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordFirmwarePrefix(
    ADMISSION_CONTEXT *Context, ULONG Stage, const AGX_FW_PREFIX *Prefix,
    const ULONGLONG *Imported) {
  HANDLE key = NULL;
  if (!Context || !Context->PhysicalDeviceObject ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1FirmwarePrefixStage", Stage);
  if (Prefix)
    WriteBinary(key, L"Wom1FirmwarePrefixLive", Prefix, sizeof(*Prefix));
  if (Imported)
    WriteBinary(key, L"Wom1FirmwarePrefixImported", Imported, 16);
  if (Stage == 4)
    WriteDword(key, L"Wom1ManagementQualificationStop", 1);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordRtkitBoot(
    ADMISSION_CONTEXT *Context, APPLE_AGX_RTKIT_SESSION_RESULT Result,
    const APPLE_AGX_RTKIT_SESSION *Session) {
  HANDLE key = NULL;
  if (Context == NULL || Session == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1RtkitBootResult", (ULONG)Result);
  WriteDword(key, L"Wom1RtkitBootPhase", (ULONG)Session->Boot.Phase);
  WriteDword(key, L"Wom1RtkitCpuReady", (ULONG)Session->CpuReady);
  WriteDword(key, L"Wom1RtkitBootBegun", (ULONG)Session->Boot.Begun);
  WriteDword(key, L"Wom1RtkitHelloSeen", (ULONG)Session->Boot.HelloSeen);
  WriteDword(key, L"Wom1RtkitEndpointMap", (ULONG)Session->Boot.EndpointMapComplete);
  WriteDword(key, L"Wom1RtkitIopPower", (ULONG)Session->Boot.IopPowerReady);
  WriteDword(key, L"Wom1RtkitApPower", (ULONG)Session->Boot.ApPowerReady);
  WriteDword(key, L"Wom1RtkitInboxControl", Session->InboxControlAtFailure);
  WriteDword(key, L"Wom1RtkitOutboxControl", Session->OutboxControlAtFailure);
  WriteDword(key, L"Wom1RtkitReceivedCount", Session->ReceivedCount);
  WriteDword(key, L"Wom1RtkitLastRxEndpoint", Session->LastRxEndpoint);
  WriteDword(key, L"Wom1RtkitLastRxPayloadLow", (ULONG)Session->LastRxPayload);
  WriteDword(key, L"Wom1RtkitLastRxPayloadHigh",
              (ULONG)(Session->LastRxPayload >> 32));
  WriteDword(key, L"Wom1RtkitEndpointMap0", Session->Boot.EndpointMap[0]);
  WriteDword(key, L"Wom1RtkitEndpointMap1", Session->Boot.EndpointMap[1]);
  WriteDword(key, L"Wom1RtkitCrashlogRequestedBytes", Session->CrashlogRequestedBytes);
  WriteDword(key, L"Wom1RtkitCrashlogCapacityBytes", Session->CrashlogCapacityBytes);
  WriteDword(key, L"Wom1RtkitCrashlogReplySent", Session->CrashlogReplySent);
  WriteDword(key, L"Wom1RtkitCrashlogCrashed", Session->CrashlogCrashed);
  WriteDword(key, L"Wom1RtkitCrashlogGpuVaLow", (ULONG)Session->CrashlogGpuAddress);
  WriteDword(key, L"Wom1RtkitCrashlogGpuVaHigh", (ULONG)(Session->CrashlogGpuAddress >> 32));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordRtkitCrashlog(
    ADMISSION_CONTEXT *Context, const VOID *Data, ULONG Bytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL || Data == NULL ||
      Bytes != APPLE_AGX_RTKIT_CRASHLOG_BYTES ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1RtkitCrashlogImage", Data, Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordPreManagementUat(
    ADMISSION_CONTEXT *Context, BOOLEAN Published,
    const APPLE_AGX_UAT_PUBLICATION_STATE *State) {
  HANDLE key = NULL;
  if (Context == NULL || State == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1PreManagementUatPublished", Published ? 1u : 0u);
  WriteDword(key, L"Wom1PreManagementUatActive", State->Active);
  WriteDword(key, L"Wom1PreManagementUatTtbr0Low", (ULONG)State->PublishedTtbr0);
  WriteDword(key, L"Wom1PreManagementUatTtbr0High", (ULONG)(State->PublishedTtbr0 >> 32));
  WriteDword(key, L"Wom1PreManagementUatTtbr1Low", (ULONG)State->PublishedTtbr1);
  WriteDword(key, L"Wom1PreManagementUatTtbr1High", (ULONG)(State->PublishedTtbr1 >> 32));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordQuery(
    PDEVICE_OBJECT DeviceObject, DXGK_QUERYADAPTERINFOTYPE Type,
    ULONG OutputDataSize, NTSTATUS Status, const VOID *OutputData) {
  HANDLE key = NULL;
  if (DeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1CleanReceipt", (ULONG)AdmissionReceiptQueryAdapterInfo);
  WriteDword(key, L"Wom1CleanQueryType", (ULONG)Type);
  WriteDword(key, L"Wom1CleanQuerySize", OutputDataSize);
  WriteDword(key, L"Wom1CleanStatus", (ULONG)Status);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  if ((ULONG)Type >= 39u && (ULONG)Type <= 46u) {
    static const PCWSTR statusNames[8] = {
        L"Wom1G1bQ39", L"Wom1G1bQ40", L"Wom1G1bQ41",
        L"Wom1G1bQ42", L"Wom1G1bQ43", L"Wom1G1bQ44",
        L"Wom1G1bQ45", L"Wom1G1bQ46"};
    WriteDword(key, statusNames[(ULONG)Type - 39u], (ULONG)Status);
    if (Type == DXGKQAITYPE_QUERYSEGMENT5 && NT_SUCCESS(Status) &&
        OutputData != NULL && OutputDataSize >= sizeof(DXGK_QUERYSEGMENTOUT5)) {
      const DXGK_QUERYSEGMENTOUT5 *segments =
          (const DXGK_QUERYSEGMENTOUT5 *)OutputData;
      if (segments->SegmentDescriptors != NULL)
        WriteDword(key, L"Wom1G1bLocalSlab",
                   (ULONG)segments->SegmentDescriptors[1].SlabSize);
    }
  }
#endif
  if (Type == DXGKQAITYPE_DRIVERCAPS) {
    ADMISSION_TYPE1_RECEIPT receipt;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = ADMISSION_QUERY_RECEIPT_VERSION;
    receipt.Bytes = sizeof(receipt);
    receipt.Type = (ULONG)Type;
    receipt.Status = (ULONG)Status;
    receipt.OutputBytes = OutputDataSize;
    if (NT_SUCCESS(Status) && OutputData != NULL &&
        OutputDataSize >= sizeof(receipt.Caps)) {
      RtlCopyMemory(&receipt.Caps, OutputData, sizeof(receipt.Caps));
      receipt.CapturedBytes = sizeof(receipt.Caps);
    }
    WriteBinary(key, L"Wom1Type1Receipt", &receipt, sizeof(receipt));
  } else if (Type == DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION) {
    ADMISSION_DISPLAY_CAPS_RECEIPT receipt;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = ADMISSION_QUERY_RECEIPT_VERSION;
    receipt.Bytes = sizeof(receipt);
    receipt.Type = (ULONG)Type;
    receipt.Status = (ULONG)Status;
    receipt.OutputBytes = OutputDataSize;
    if (NT_SUCCESS(Status) && OutputData != NULL &&
        OutputDataSize >= sizeof(receipt.Caps)) {
      RtlCopyMemory(&receipt.Caps, OutputData, sizeof(receipt.Caps));
      receipt.CapturedBytes = sizeof(receipt.Caps);
    }
    WriteBinary(key, L"Wom1DisplayCapsReceipt", &receipt, sizeof(receipt));
  } else if (Type == DXGKQAITYPE_WDDMDEVICECAPS) {
    ADMISSION_WDDM_DEVICE_CAPS_RECEIPT receipt;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = ADMISSION_QUERY_RECEIPT_VERSION;
    receipt.Bytes = sizeof(receipt);
    receipt.Type = (ULONG)Type;
    receipt.Status = (ULONG)Status;
    receipt.OutputBytes = OutputDataSize;
    if (NT_SUCCESS(Status) && OutputData != NULL &&
        OutputDataSize >= sizeof(receipt.Caps)) {
      RtlCopyMemory(&receipt.Caps, OutputData, sizeof(receipt.Caps));
      receipt.CapturedBytes = sizeof(receipt.Caps);
    }
    WriteBinary(key, L"Wom1WddmDeviceCapsReceipt", &receipt,
                sizeof(receipt));
  }
  ZwClose(key);
}

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
typedef struct _ADMISSION_G3_DMA_CONTEXT_RECEIPT {
  ULONG Version, Bytes, Flags, NodeOrdinal, EngineAffinity;
  ULONG DmaBufferSize, DmaBufferSegmentSet, DmaPrivateBytes;
  ULONG AllocationListSize, PatchListSize;
  ULONGLONG SystemTime;
} ADMISSION_G3_DMA_CONTEXT_RECEIPT;

typedef struct _ADMISSION_G3_DMA_ALLOCATION_RECEIPT {
  ULONG Version, Bytes, Sequence, Kind, Status, Count;
  ULONG Flags, PrivateBytes, FirstPrivateBytes;
  ULONG InputPresent, OutputPresent, Reserved;
  ULONGLONG FirstSize, SystemTime;
} ADMISSION_G3_DMA_ALLOCATION_RECEIPT;

static volatile LONG g3DmaPoolArmed;
static volatile LONG g3DmaPoolSequence;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3DmaContext(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_CREATECONTEXT *Args) {
  ADMISSION_G3_DMA_CONTEXT_RECEIPT receipt;
  LARGE_INTEGER now;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Args == NULL || !Args->Flags.GdiContext ||
      Args->hContext == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Flags = Args->Flags.Value;
  receipt.NodeOrdinal = Args->NodeOrdinal;
  receipt.EngineAffinity = Args->EngineAffinity;
  receipt.DmaBufferSize = Args->ContextInfo.DmaBufferSize;
  receipt.DmaBufferSegmentSet = Args->ContextInfo.DmaBufferSegmentSet;
  receipt.DmaPrivateBytes = Args->ContextInfo.DmaBufferPrivateDataSize;
  receipt.AllocationListSize = Args->ContextInfo.AllocationListSize;
  receipt.PatchListSize = Args->ContextInfo.PatchLocationListSize;
  KeQuerySystemTime(&now);
  receipt.SystemTime = (ULONGLONG)now.QuadPart;
  InterlockedExchange(&g3DmaPoolSequence, 0);
  InterlockedExchange(&g3DmaPoolArmed, 1);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G3DmaContext", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

static void AdmissionRecordGpuvaG3DmaAllocation(
    PDEVICE_OBJECT DeviceObject, ULONG Kind, ULONG Count, ULONG Flags,
    ULONG PrivateBytes, ULONG FirstPrivateBytes, ULONG InputPresent,
    ULONG OutputPresent, ULONGLONG FirstSize, NTSTATUS Status) {
  static const PCWSTR names[16] = {
      L"Wom1G3DmaOp00", L"Wom1G3DmaOp01", L"Wom1G3DmaOp02",
      L"Wom1G3DmaOp03", L"Wom1G3DmaOp04", L"Wom1G3DmaOp05",
      L"Wom1G3DmaOp06", L"Wom1G3DmaOp07", L"Wom1G3DmaOp08",
      L"Wom1G3DmaOp09", L"Wom1G3DmaOp10", L"Wom1G3DmaOp11",
      L"Wom1G3DmaOp12", L"Wom1G3DmaOp13", L"Wom1G3DmaOp14",
      L"Wom1G3DmaOp15"};
  ADMISSION_G3_DMA_ALLOCATION_RECEIPT receipt;
  LARGE_INTEGER now;
  LONG sequence;
  HANDLE key = NULL;
  if (DeviceObject == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&g3DmaPoolArmed, 0, 0) == 0)
    return;
  sequence = InterlockedIncrement(&g3DmaPoolSequence);
  if (sequence <= 0 || sequence > 512)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Sequence = (ULONG)sequence;
  receipt.Kind = Kind;
  receipt.Status = (ULONG)Status;
  receipt.Count = Count;
  receipt.Flags = Flags;
  receipt.PrivateBytes = PrivateBytes;
  receipt.FirstPrivateBytes = FirstPrivateBytes;
  receipt.InputPresent = InputPresent;
  receipt.OutputPresent = OutputPresent;
  receipt.FirstSize = FirstSize;
  KeQuerySystemTime(&now);
  receipt.SystemTime = (ULONGLONG)now.QuadPart;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, names[(sequence - 1) & 15], &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3DmaCreate(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_CREATEALLOCATION *Args,
    NTSTATUS Status) {
  const DXGK_ALLOCATIONINFO *first =
      Args != NULL && Args->NumAllocations != 0u &&
      Args->pAllocationInfo != NULL ? Args->pAllocationInfo : NULL;
  AdmissionRecordGpuvaG3DmaAllocation(DeviceObject, 2u,
      Args == NULL ? 0u : Args->NumAllocations, 0u,
      Args == NULL ? 0u : Args->PrivateDriverDataSize,
      first == NULL ? 0u : first->PrivateDriverDataSize,
      first != NULL && first->pPrivateDriverData != NULL,
      first != NULL && first->hAllocation != NULL,
      first == NULL ? 0ULL : (ULONGLONG)first->Size, Status);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3DmaOpen(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_OPENALLOCATION *Args,
    NTSTATUS Status) {
  const DXGK_OPENALLOCATIONINFO *first =
      Args != NULL && Args->NumAllocations != 0u &&
      Args->pOpenAllocation != NULL ? Args->pOpenAllocation : NULL;
  AdmissionRecordGpuvaG3DmaAllocation(DeviceObject, 3u,
      Args == NULL ? 0u : Args->NumAllocations,
      Args == NULL ? 0u : Args->Flags.Value,
      Args == NULL ? 0u : Args->PrivateDriverSize,
      first == NULL ? 0u : first->PrivateDriverDataSize,
      first != NULL && first->hAllocation != 0u,
      first != NULL && first->hDeviceSpecificAllocation != NULL,
      0ULL, Status);
}

typedef struct _ADMISSION_G3_QUERY_RECEIPT {
  ULONG Version, Bytes, Type, Status;
  ULONG InputBytes, OutputBytes, PhysicalAdapterIndex, LevelIndex;
  ULONG Values[8];
} ADMISSION_G3_QUERY_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3Query(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_QUERYADAPTERINFO *Query,
    NTSTATUS Status, UINT MmuCount) {
  ADMISSION_G3_QUERY_RECEIPT receipt;
  PCWSTR name;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Query == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  if (Query->Type == DXGKQAITYPE_GPUMMUCAPS) {
    const DXGK_QUERYGPUMMUCAPSIN *input;
    const DXGK_GPUMMUCAPS *caps;
    name = L"Wom1G3Q13";
    RtlZeroMemory(&receipt, sizeof(receipt));
    if (Query->pInputData != NULL &&
        Query->InputDataSize >= sizeof(*input)) {
      input = (const DXGK_QUERYGPUMMUCAPSIN *)Query->pInputData;
      receipt.PhysicalAdapterIndex = input->PhysicalAdapterIndex;
    }
    if (NT_SUCCESS(Status) && Query->pOutputData != NULL &&
        Query->OutputDataSize >= sizeof(*caps)) {
      caps = (const DXGK_GPUMMUCAPS *)Query->pOutputData;
      receipt.Values[0] = caps->ReadOnlyMemorySupported;
      receipt.Values[1] = caps->ExplicitPageTableInvalidation;
      receipt.Values[2] = caps->PageTableUpdateRequireAddressSpaceIdle;
      receipt.Values[3] = (ULONG)caps->PageTableUpdateMode;
      receipt.Values[4] = caps->VirtualAddressBitCount;
      receipt.Values[5] = caps->PageTableLevelCount;
      receipt.Values[6] = caps->LeafPageTableSizeFor64KPagesInBytes;
      receipt.Values[7] = caps->DualPteSupported;
    }
  } else if (Query->Type == DXGKQAITYPE_PAGETABLELEVELDESC) {
    const DXGK_QUERYPAGETABLELEVELDESCIN *input;
    const DXGK_PAGE_TABLE_LEVEL_DESC *level;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.LevelIndex = MAXULONG;
    if (Query->pInputData != NULL &&
        Query->InputDataSize >= sizeof(*input)) {
      input = (const DXGK_QUERYPAGETABLELEVELDESCIN *)Query->pInputData;
      receipt.PhysicalAdapterIndex = input->PhysicalAdapterIndex;
      receipt.LevelIndex = input->LevelIndex;
    }
    name = receipt.LevelIndex == 0u ? L"Wom1G3Q14L0" :
           receipt.LevelIndex == 1u ? L"Wom1G3Q14L1" :
           receipt.LevelIndex == 2u ? L"Wom1G3Q14L2" : L"Wom1G3Q14Other";
    if (NT_SUCCESS(Status) && Query->pOutputData != NULL &&
        Query->OutputDataSize >= sizeof(*level)) {
      level = (const DXGK_PAGE_TABLE_LEVEL_DESC *)Query->pOutputData;
      receipt.Values[0] = level->PageTableIndexBitCount;
      receipt.Values[1] = level->PageTableSegmentId;
      receipt.Values[2] = level->PagingProcessPageTableSegmentId;
      receipt.Values[3] = level->PageTableSizeInBytes;
      receipt.Values[4] = level->PageTableAlignmentInBytes;
    }
  } else if (Query->Type == DXGKQAITYPE_QUERYMMUCOUNT) {
    const DXGK_QUERYMMUCOUNTIN *input;
    const DXGK_QUERYMMUCOUNTOUT *output;
    name = L"Wom1G3Q45";
    RtlZeroMemory(&receipt, sizeof(receipt));
    if (Query->pInputData != NULL &&
        Query->InputDataSize >= sizeof(*input)) {
      input = (const DXGK_QUERYMMUCOUNTIN *)Query->pInputData;
      receipt.PhysicalAdapterIndex = input->PhysicalAdapterIndex;
    }
    if (NT_SUCCESS(Status) && Query->pOutputData != NULL &&
        Query->OutputDataSize >= sizeof(*output)) {
      output = (const DXGK_QUERYMMUCOUNTOUT *)Query->pOutputData;
      receipt.Values[0] = output->MmuCount;
    }
  } else if (Query->Type == DXGKQAITYPE_QUERYMMUS) {
    const DXGK_QUERYMMUSIN *input;
    const DXGK_QUERYMMUSOUT *output;
    name = L"Wom1G3Q46";
    RtlZeroMemory(&receipt, sizeof(receipt));
    if (Query->pInputData != NULL &&
        Query->InputDataSize >= sizeof(*input)) {
      input = (const DXGK_QUERYMMUSIN *)Query->pInputData;
      receipt.PhysicalAdapterIndex = input->PhysicalAdapterIndex;
    }
    if (NT_SUCCESS(Status) && Query->pOutputData != NULL &&
        Query->OutputDataSize >= sizeof(*output)) {
      ULONGLONG size;
      output = (const DXGK_QUERYMMUSOUT *)Query->pOutputData;
      receipt.Values[0] = output->DisplayMmuId;
      receipt.Values[4] = output->MmuDescriptors != NULL;
      if (MmuCount != 0u && output->MmuDescriptors != NULL) {
        size = output->MmuDescriptors[0].Size;
        receipt.Values[1] = (ULONG)size;
        receipt.Values[2] = (ULONG)(size >> 32);
        receipt.Values[3] = output->MmuDescriptors[0].Flags.Value;
      }
    }
  } else return;
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Type = (ULONG)Query->Type;
  receipt.Status = (ULONG)Status;
  receipt.InputBytes = Query->InputDataSize;
  receipt.OutputBytes = Query->OutputDataSize;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject,
      PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, name, &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_G3_NODE_RECEIPT {
  ULONG Version, Bytes, NodeOrdinal, Status;
  ULONG EngineType, GpuMmuSupported, IoMmuSupported, Flags;
} ADMISSION_G3_NODE_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3Node(
    PDEVICE_OBJECT DeviceObject, UINT NodeOrdinal,
    const DXGKARG_GETNODEMETADATA *Metadata, NTSTATUS Status) {
  ADMISSION_G3_NODE_RECEIPT receipt;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Metadata == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.NodeOrdinal = NodeOrdinal;
  receipt.Status = (ULONG)Status;
  if (NT_SUCCESS(Status)) {
    receipt.EngineType = Metadata->EngineType;
    receipt.GpuMmuSupported = Metadata->GpuMmuSupported;
    receipt.IoMmuSupported = Metadata->IoMmuSupported;
    receipt.Flags = Metadata->Flags.Value;
  }
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject,
      PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  /* Keep the CPU paging node from overwriting the render-node evidence. */
  WriteBinary(key, NodeOrdinal == 1u ? L"Wom1G3Node1" : L"Wom1G3Node0",
              &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_G3_CREATE_INPUT_RECEIPT {
  ULONG Version, Bytes, Flags, NumPasid;
  ULONG PasidArrayPresent, DxgkProcessPresent, AdapterStarted, Irql;
} ADMISSION_G3_CREATE_INPUT_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3CreateInput(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_CREATEPROCESS *Args,
    BOOLEAN AdapterStarted, KIRQL CurrentIrql) {
  ADMISSION_G3_CREATE_INPUT_RECEIPT receipt;
  HANDLE key = NULL;
  if (DeviceObject == NULL || CurrentIrql != PASSIVE_LEVEL)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.AdapterStarted = AdapterStarted ? 1u : 0u;
  receipt.Irql = (ULONG)CurrentIrql;
  if (Args != NULL) {
    receipt.Flags = Args->Flags.Value;
    receipt.NumPasid = Args->NumPasid;
    receipt.PasidArrayPresent = Args->pPasid != NULL;
    receipt.DxgkProcessPresent = Args->hDxgkProcess != NULL;
  }
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G3CreateInput", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_G3_CONTEXT_INPUT_RECEIPT {
  ULONG Version, Bytes, Flags, NodeOrdinal;
  ULONG EngineAffinity, PrivateDriverDataSize, RuntimeHandlePresent, Irql;
} ADMISSION_G3_CONTEXT_INPUT_RECEIPT;

typedef struct _ADMISSION_G3_DEVICE_INPUT_RECEIPT {
  ULONG Version, Bytes, Flags, Pasid;
  ULONG ProcessPresent, RuntimeHandlePresent, Irql;
} ADMISSION_G3_DEVICE_INPUT_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3DeviceInput(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_CREATEDEVICE *Args,
    KIRQL CurrentIrql) {
  ADMISSION_G3_DEVICE_INPUT_RECEIPT receipt;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Args == NULL || CurrentIrql != PASSIVE_LEVEL)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Flags = Args->Flags.Value;
  receipt.Pasid = Args->Pasid;
  receipt.ProcessPresent = Args->hKmdProcess != NULL;
  receipt.RuntimeHandlePresent = Args->hDevice != NULL;
  receipt.Irql = (ULONG)CurrentIrql;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3DeviceInput", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordPagingDiscard(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1PagingDiscard", &Context->PagingDiscard,
              sizeof(Context->PagingDiscard));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordDeviceGate(
    ADMISSION_CONTEXT *Context, const DXGKARG_CREATEDEVICE *Args, ULONG Reason,
    NTSTATUS Status) {
  ADMISSION_DEVICE_GATE_RECEIPT *gate, receipt;
  LARGE_INTEGER now;
  HANDLE key = NULL;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  gate = &Context->DeviceGate;
  now = KeQueryPerformanceCounter(NULL);
  if (Reason != ADMISSION_DEVICE_GATE_ADMITTED) {
    gate->RefusedReason = Reason;
    gate->RefusedStatus = (ULONG)Status;
    gate->RefusedFlags = Args == NULL ? MAXULONG : Args->Flags.Value;
    gate->RefusedProcessId = HandleToULong(PsGetCurrentProcessId());
    gate->RefusedLive = Context->ObjectAdapter.DeviceCount;
    gate->RefusedQpc = (ULONGLONG)now.QuadPart;
    InterlockedIncrement(&gate->Refused);
  }
  receipt = *gate;
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Live = Context->ObjectAdapter.DeviceCount;
  receipt.Peak = Context->ObjectAdapter.DevicePeak;
  receipt.Created = Context->ObjectAdapter.DevicesCreated;
  receipt.Destroyed = Context->ObjectAdapter.DevicesDestroyed;
  receipt.Qpc = (ULONGLONG)now.QuadPart;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1DeviceGate", &receipt, sizeof(receipt));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3ContextInput(
    PDEVICE_OBJECT DeviceObject, const DXGKARG_CREATECONTEXT *Args,
    KIRQL CurrentIrql) {
  ADMISSION_G3_CONTEXT_INPUT_RECEIPT receipt;
  HANDLE key = NULL;
  if (DeviceObject == NULL || Args == NULL || CurrentIrql != PASSIVE_LEVEL)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Flags = Args->Flags.Value;
  receipt.NodeOrdinal = Args->NodeOrdinal;
  receipt.EngineAffinity = Args->EngineAffinity;
  receipt.PrivateDriverDataSize = Args->PrivateDriverDataSize;
  receipt.RuntimeHandlePresent = Args->hContext != NULL;
  receipt.Irql = (ULONG)CurrentIrql;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G3ContextInput", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_G3_PAGING_INPUT_RECEIPT {
  ULONG Version, Bytes, Operation, Irql;
  ULONG DmaSize, PrivateSize, DmaPresent, PrivatePresent;
  ULONG UpdateMode, Level, StartIndex, Count;
  ULONG Flags, Reserved0, PtePresent, Pte64Present;
  ULONG ProcessPresent, AllocationPresent;
  ULONGLONG PageTableAddress, FirstPteVirtualAddress;
  ULONGLONG DriverProtection;
} ADMISSION_G3_PAGING_INPUT_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3PagingInput(
    ADMISSION_CONTEXT *Context, const DXGKARG_BUILDPAGINGBUFFER *Args,
    ULONG CurrentIrql) {
  ADMISSION_G3_PAGING_INPUT_RECEIPT receipt;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Args == NULL || CurrentIrql != PASSIVE_LEVEL ||
      Args->Operation != DXGK_OPERATION_UPDATE_PAGE_TABLE)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 2u;
  receipt.Bytes = sizeof(receipt);
  receipt.Operation = (ULONG)Args->Operation;
  receipt.Irql = CurrentIrql;
  receipt.DmaSize = Args->DmaSize;
  receipt.PrivateSize = Args->DmaBufferPrivateDataSize;
  receipt.DmaPresent = Args->pDmaBuffer != NULL;
  receipt.PrivatePresent = Args->pDmaBufferPrivateData != NULL;
  receipt.UpdateMode = (ULONG)Args->UpdatePageTable.UpdateMode;
  receipt.Level = Args->UpdatePageTable.PageTableLevel;
  receipt.StartIndex = Args->UpdatePageTable.StartIndex;
  receipt.Count = Args->UpdatePageTable.NumPageTableEntries;
  C_ASSERT(sizeof(Args->UpdatePageTable.Flags) == sizeof(receipt.Flags));
  RtlCopyMemory(&receipt.Flags, &Args->UpdatePageTable.Flags,
                sizeof(receipt.Flags));
  receipt.Reserved0 = Args->UpdatePageTable.Reserved0;
  receipt.PtePresent = Args->UpdatePageTable.pPageTableEntries != NULL;
  receipt.Pte64Present = Args->UpdatePageTable.pPageTableEntries64KB != NULL;
  receipt.ProcessPresent = Args->UpdatePageTable.hProcess != NULL;
  receipt.AllocationPresent = Args->UpdatePageTable.hAllocation != NULL;
  receipt.PageTableAddress =
      (ULONGLONG)(ULONG_PTR)Args->UpdatePageTable.PageTableAddress.CpuVirtual;
  receipt.FirstPteVirtualAddress =
      Args->UpdatePageTable.FirstPteVirtualAddress;
  receipt.DriverProtection = Args->UpdatePageTable.DriverProtection;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G3PagingInput", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

typedef struct _ADMISSION_G3_WORK_INPUT_RECEIPT {
  ULONG Version, Bytes, Operation, Irql;
  ULONG DmaSize, PrivateSize, MultipassOffset, DmaBufferWriteOffset;
  ULONG Direction, Flags, Pattern, Reserved;
  ULONGLONG SystemContext, Allocation, AllocationOffset;
  ULONGLONG SourceVa, DestinationVa, WorkBytes;
  ULONGLONG SourcePageTable, DestinationPageTable;
} ADMISSION_G3_WORK_INPUT_RECEIPT;

_Use_decl_annotations_ void AdmissionRecordGpuvaG3WorkInput(
    ADMISSION_CONTEXT *Context, const DXGKARG_BUILDPAGINGBUFFER *Args,
    ULONG CurrentIrql) {
  ADMISSION_G3_WORK_INPUT_RECEIPT receipt;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Args == NULL || CurrentIrql != PASSIVE_LEVEL ||
      (Args->Operation != DXGK_OPERATION_VIRTUAL_FILL &&
       Args->Operation != DXGK_OPERATION_VIRTUAL_TRANSFER &&
       Args->Operation != DXGK_OPERATION_SIGNAL_MONITORED_FENCE))
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Operation = (ULONG)Args->Operation;
  receipt.Irql = CurrentIrql;
  receipt.DmaSize = Args->DmaSize;
  receipt.PrivateSize = Args->DmaBufferPrivateDataSize;
  receipt.MultipassOffset = Args->MultipassOffset;
  receipt.DmaBufferWriteOffset = Args->DmaBufferWriteOffset;
  receipt.SystemContext = (ULONGLONG)(ULONG_PTR)Args->hSystemContext;
  if (Args->Operation == DXGK_OPERATION_VIRTUAL_FILL) {
    receipt.Allocation = (ULONGLONG)(ULONG_PTR)Args->FillVirtual.hAllocation;
    receipt.AllocationOffset = Args->FillVirtual.AllocationOffsetInBytes;
    receipt.DestinationVa = Args->FillVirtual.DestinationVirtualAddress;
    receipt.WorkBytes = Args->FillVirtual.FillSizeInBytes;
    receipt.Pattern = Args->FillVirtual.FillPattern;
  } else if (Args->Operation == DXGK_OPERATION_VIRTUAL_TRANSFER) {
    receipt.Allocation =
        (ULONGLONG)(ULONG_PTR)Args->TransferVirtual.hAllocation;
    receipt.AllocationOffset =
        Args->TransferVirtual.AllocationOffsetInBytes;
    receipt.SourceVa = Args->TransferVirtual.SourceVirtualAddress;
    receipt.DestinationVa =
        Args->TransferVirtual.DestinationVirtualAddress;
    receipt.WorkBytes = Args->TransferVirtual.TransferSizeInBytes;
    receipt.SourcePageTable = Args->TransferVirtual.SourcePageTable;
    receipt.DestinationPageTable =
        Args->TransferVirtual.DestinationPageTable;
    receipt.Direction = (ULONG)Args->TransferVirtual.TransferDirection;
    receipt.Flags = Args->TransferVirtual.Flags.Flags;
  } else {
    receipt.DestinationVa =
        Args->SignalMonitoredFence.MonitoredFenceGpuVa;
    receipt.WorkBytes = sizeof(Args->SignalMonitoredFence.MonitoredFenceValue);
  }
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G3WorkInput", &receipt, sizeof(receipt));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3PagingResult(
    ADMISSION_CONTEXT *Context, NTSTATUS Status) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteDword(key, L"Wom1G3PagingStatus", (ULONG)Status);
  (void)ZwFlushKey(key);
  ZwClose(key);
}

/* EXP1073 live dump: a VidMm worker deadlocked in AdmissionGpuvaG3BuildPagingBuffer
 * -> AdmissionRecordGpuvaG3UnpublishedGroups -> NtFlushKey -> CmpDoFileWrite
 * while it ran inside MmRotatePhysicalView (eviction, TransferToSystem), and
 * every later GPU submission waited without a TDR. EXP996 removed only the
 * success-path receipts. The paging DDI's remaining receipts (flush failure,
 * paging failure, unpublished groups, paging wait) are copied here and
 * written by a work item, so DxgkDdiBuildPagingBuffer does no registry I/O. */
enum {
  AdmissionPagingReceiptDdiStatus = 1024u,
  AdmissionPagingReceiptFlush = 1u,
  AdmissionPagingReceiptFailure = 2u,
  AdmissionPagingReceiptUnpublished = 4u,
  AdmissionPagingReceiptWait = 8u,
  AdmissionPagingReceiptLeaf64K = 16u,
  AdmissionPagingReceiptSystemGroups = 32u,
  AdmissionPagingReceiptSystemShapes = 64u,
  AdmissionPagingReceiptPoolDemand = 128u,
  AdmissionPagingReceiptOmittedLeaves = 512u,
  AdmissionPagingReceiptBrokerFailures = 256u,
  AdmissionPagingReceiptNativePteRefusal = 2048u,
  AdmissionPagingReceiptLiveWait = 4096u,
  AdmissionPagingReceiptAllocProbe = 8192u
};
typedef struct _ADMISSION_PAGING_RECEIPTS {
  KSPIN_LOCK Lock;
  PIO_WORKITEM WorkItem;
  KEVENT Idle;
  volatile LONG Queued, Stopping;
  ULONG Dirty;
  ADMISSION_G3_FLUSH_RECEIPT Flush;
  ADMISSION_G3_PAGING_FAILURE Failure;
  ULONGLONG Unpublished[32];
  ULONGLONG Leaf64K[32];
  ULONGLONG SystemGroups[8];
  ADMISSION_G3_SYSTEM_SHAPE SystemShapes[ADMISSION_G3_SYSTEM_SHAPE_COUNT];
  ADMISSION_POOL_DEMAND_RECEIPT PoolDemand;
  ADMISSION_G3_BROKER_FAILURES Broker;
  ADMISSION_OMITTED_LEAVES Omitted;
  ADMISSION_NATIVE_PTE_REFUSAL NativePteRefusal;
  ADMISSION_G3_LIVE_WAIT_RECEIPT LiveWait;
  /* Only the serial worker writes this snapshot. Keep the 3912-byte buffer
   * off the kernel stack; publishers touch LiveWait under Lock only. */
  ADMISSION_G3_LIVE_WAIT_RECEIPT LiveWaitSnapshot;
  /* POOL-PROBE Wom1PoolAllocProbe (928 bytes): staged copy, and the
   * worker's snapshot kept off its stack like LiveWaitSnapshot. */
  ADMISSION_POOL_ALLOC_PROBE_RECEIPT AllocProbe;
  ADMISSION_POOL_ALLOC_PROBE_RECEIPT AllocProbeSnapshot;
} ADMISSION_PAGING_RECEIPTS;

static IO_WORKITEM_ROUTINE AdmissionPagingReceiptWorker;

static void AdmissionPagingReceiptStage(ADMISSION_CONTEXT *Context,
                                        ULONG Kind, const VOID *Data) {
  ADMISSION_PAGING_RECEIPTS *receipts =
      (ADMISSION_PAGING_RECEIPTS *)Context->PagingReceipts;
  BOOLEAN queue = FALSE;
  KIRQL oldIrql;
  if (receipts == NULL) return;
  KeAcquireSpinLock(&receipts->Lock, &oldIrql);
  if (InterlockedCompareExchange(&receipts->Stopping, 0, 0) == 0) {
    if (Kind == AdmissionPagingReceiptFlush)
      RtlCopyMemory(&receipts->Flush, Data, sizeof(receipts->Flush));
    else if (Kind == AdmissionPagingReceiptFailure)
      RtlCopyMemory(&receipts->Failure, Data, sizeof(receipts->Failure));
    else if (Kind == AdmissionPagingReceiptUnpublished)
      RtlCopyMemory(receipts->Unpublished, Data, sizeof(receipts->Unpublished));
    else if (Kind == AdmissionPagingReceiptLeaf64K)
      RtlCopyMemory(receipts->Leaf64K, Data, sizeof(receipts->Leaf64K));
    else if (Kind == AdmissionPagingReceiptSystemGroups)
      RtlCopyMemory(receipts->SystemGroups, Data, sizeof(receipts->SystemGroups));
    else if (Kind == AdmissionPagingReceiptSystemShapes)
      RtlCopyMemory(receipts->SystemShapes, Data, sizeof(receipts->SystemShapes));
    else if (Kind == AdmissionPagingReceiptPoolDemand)
      RtlCopyMemory(&receipts->PoolDemand, Data, sizeof(receipts->PoolDemand));
    else if (Kind == AdmissionPagingReceiptAllocProbe)
      RtlCopyMemory(&receipts->AllocProbe, Data, sizeof(receipts->AllocProbe));
    else if (Kind == AdmissionPagingReceiptBrokerFailures)
      RtlCopyMemory(&receipts->Broker, Data, sizeof(receipts->Broker));
    else if (Kind == AdmissionPagingReceiptOmittedLeaves)
      RtlCopyMemory(&receipts->Omitted, Data, sizeof(receipts->Omitted));
    else if (Kind == AdmissionPagingReceiptNativePteRefusal)
      RtlCopyMemory(&receipts->NativePteRefusal, Data,
                    sizeof(receipts->NativePteRefusal));
    else if (Kind == AdmissionPagingReceiptLiveWait) {
      const ADMISSION_G3_LIVE_WAIT_ENTRY *entry = (const ADMISSION_G3_LIVE_WAIT_ENTRY *)Data;
      ADMISSION_G3_LIVE_WAIT_RECEIPT *r = &receipts->LiveWait;
      ULONG slot = (ULONG)(r->Total % ADMISSION_LIVE_WAIT_ENTRIES);
      r->Version = 1u; r->Bytes = sizeof(*r);
      if (r->Total >= ADMISSION_LIVE_WAIT_ENTRIES) ++r->Overwritten;
      r->Entries[slot] = *entry;
      r->Entries[slot].Sequence = ++r->Total;
      if (entry->Reason < AdmissionLiveWaitReasonCount) ++r->Histogram[entry->Reason];
    }
    receipts->Dirty |= Kind;
    if (InterlockedCompareExchange(&receipts->Queued, 1, 0) == 0) {
      KeClearEvent(&receipts->Idle);
      queue = TRUE;
    }
  }
  KeReleaseSpinLock(&receipts->Lock, oldIrql);
  if (queue)
    IoQueueWorkItem(receipts->WorkItem, AdmissionPagingReceiptWorker,
                    DelayedWorkQueue, Context);
}

void AdmissionQueueDdiStatus(ADMISSION_CONTEXT *Context) {
  if (Context != NULL && KeGetCurrentIrql() <= DISPATCH_LEVEL)
    AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptDdiStatus, NULL);
}

static void AdmissionPagingReceiptWrite(ADMISSION_CONTEXT *Context,
    PCWSTR Name, const VOID *Value, ULONG Bytes, BOOLEAN Flush) {
  HANDLE key = NULL;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, Name, Value, Bytes);
  if (Flush) (void)ZwFlushKey(key);
  ZwClose(key);
}

static VOID AdmissionPagingReceiptWorker(_In_ PDEVICE_OBJECT Device,
                                         _In_opt_ PVOID Context) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Context;
  ADMISSION_PAGING_RECEIPTS *receipts;
  UNREFERENCED_PARAMETER(Device);
  if (context == NULL || context->PagingReceipts == NULL) return;
  receipts = (ADMISSION_PAGING_RECEIPTS *)context->PagingReceipts;
  for (;;) {
    ADMISSION_G3_FLUSH_RECEIPT flush;
    ADMISSION_G3_PAGING_FAILURE failure;
    ULONGLONG unpublished[32], leaf64k[32], groups[8];
    ADMISSION_G3_SYSTEM_SHAPE shapes[ADMISSION_G3_SYSTEM_SHAPE_COUNT];
    ADMISSION_POOL_DEMAND_RECEIPT pool;
    ADMISSION_G3_BROKER_FAILURES broker;
    ADMISSION_OMITTED_LEAVES omitted;
    ADMISSION_NATIVE_PTE_REFUSAL native;
    ADMISSION_G3_PAGING_WAIT_RECEIPT wait;
    ULONG dirty;
    KIRQL oldIrql;
    KeAcquireSpinLock(&receipts->Lock, &oldIrql);
    dirty = receipts->Dirty;
    if (dirty & AdmissionPagingReceiptLiveWait)
      RtlCopyMemory(&receipts->LiveWaitSnapshot, &receipts->LiveWait,
                    sizeof(receipts->LiveWaitSnapshot));
    if (dirty & AdmissionPagingReceiptAllocProbe)
      RtlCopyMemory(&receipts->AllocProbeSnapshot, &receipts->AllocProbe,
                    sizeof(receipts->AllocProbeSnapshot));
    receipts->Dirty = 0u;
    RtlCopyMemory(&flush, &receipts->Flush, sizeof(flush));
    RtlCopyMemory(&failure, &receipts->Failure, sizeof(failure));
    RtlCopyMemory(unpublished, receipts->Unpublished, sizeof(unpublished));
    RtlCopyMemory(leaf64k, receipts->Leaf64K, sizeof(leaf64k));
    RtlCopyMemory(groups, receipts->SystemGroups, sizeof(groups));
    RtlCopyMemory(shapes, receipts->SystemShapes, sizeof(shapes));
    RtlCopyMemory(&pool, &receipts->PoolDemand, sizeof(pool));
    RtlCopyMemory(&broker, &receipts->Broker, sizeof(broker));
    RtlCopyMemory(&omitted, &receipts->Omitted, sizeof(omitted));
    RtlCopyMemory(&native, &receipts->NativePteRefusal, sizeof(native));
    if (dirty == 0u) {
      /* Cleared under the lock that Stage sets Dirty under: no lost wakeup. */
      InterlockedExchange(&receipts->Queued, 0);
      KeSetEvent(&receipts->Idle, IO_NO_INCREMENT, FALSE);
      KeReleaseSpinLock(&receipts->Lock, oldIrql);
      return;
    }
    KeReleaseSpinLock(&receipts->Lock, oldIrql);
    if (dirty & AdmissionPagingReceiptLiveWait)
      AdmissionPagingReceiptWrite(context, L"Wom1G3LivePagingWait",
          &receipts->LiveWaitSnapshot, sizeof(receipts->LiveWaitSnapshot), FALSE);
    if (dirty & AdmissionPagingReceiptDdiStatus)
      AdmissionWriteDdiStatuses(context);
    if (dirty & AdmissionPagingReceiptOmittedLeaves)
      AdmissionPagingReceiptWrite(context, L"Wom1G4OmittedLeaves",
                                  &omitted, sizeof(omitted), TRUE);
    if (dirty & AdmissionPagingReceiptNativePteRefusal)
      /* Flushed: a later device removal or bugcheck must keep the page. */
      AdmissionPagingReceiptWrite(context, L"Wom1G3NativePteRefusal",
                                  &native, sizeof(native), TRUE);
    if (dirty & AdmissionPagingReceiptFlush)
      AdmissionPagingReceiptWrite(context, L"Wom1G3FlushInput", &flush,
                                  sizeof(flush), FALSE);
    if (dirty & AdmissionPagingReceiptFailure)
      AdmissionPagingReceiptWrite(context, L"Wom1G3PagingFailure", &failure,
                                  sizeof(failure), TRUE);
    if (dirty & AdmissionPagingReceiptBrokerFailures)
      AdmissionPagingReceiptWrite(context, L"Wom1G3BrokerFailures", &broker,
                                  sizeof(broker), TRUE);
    if (dirty & AdmissionPagingReceiptUnpublished)
      AdmissionPagingReceiptWrite(context, L"Wom1G3UnpublishedGroups",
                                  unpublished, sizeof(unpublished), TRUE);
    if (dirty & AdmissionPagingReceiptLeaf64K)
      /* Flushed: EXP1239 needs it after a GPU fault/bugcheck. */
      AdmissionPagingReceiptWrite(context, L"Wom1G3Leaf64KPtes",
                                  leaf64k, sizeof(leaf64k), TRUE);
    if (dirty & AdmissionPagingReceiptSystemGroups)
      AdmissionPagingReceiptWrite(context, L"Wom1G3SystemGroups",
                                  groups, sizeof(groups), TRUE);
    if (dirty & AdmissionPagingReceiptSystemShapes)
      /* Flushed: EXP1242 needs it after a TDR bugcheck. */
      AdmissionPagingReceiptWrite(context, L"Wom1G3SystemShapes",
                                  shapes, sizeof(shapes), TRUE);
    if (dirty & AdmissionPagingReceiptPoolDemand)
      /* Flushed only when a failure count is set: a bugcheck after a failed
       * commit must still show it. */
      AdmissionPagingReceiptWrite(context, L"Wom1M2PoolDemand", &pool,
          sizeof(pool),
          (BOOLEAN)(pool.Stats.CommitFailures || pool.Stats.ReleaseFailures ||
                    pool.Stats.Unaligned || pool.Stats.RefUnderflows));
    if (dirty & AdmissionPagingReceiptAllocProbe)
      /* Flushed: a one-shot diagnostic that must survive a later reset. */
      AdmissionPagingReceiptWrite(context, L"Wom1PoolAllocProbe",
          &receipts->AllocProbeSnapshot, sizeof(receipts->AllocProbeSnapshot),
          TRUE);
    if ((dirty & AdmissionPagingReceiptWait) &&
        InterlockedExchange(&context->G3PagingWaitDirty, 0) != 0) {
      RtlCopyMemory(&wait, &context->G3PagingWait, sizeof(wait));
      AdmissionPagingReceiptWrite(context, L"Wom1G3PagingWait", &wait,
                                  sizeof(wait), FALSE);
    }
  }
}

_Use_decl_annotations_ NTSTATUS AdmissionPagingReceiptsStart(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_PAGING_RECEIPTS *receipts;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL)
    return STATUS_INVALID_PARAMETER;
  if (Context->PagingReceipts != NULL) return STATUS_SUCCESS;
  receipts = (ADMISSION_PAGING_RECEIPTS *)ExAllocatePool2(
      POOL_FLAG_NON_PAGED, sizeof(*receipts), ADMISSION_POOL_TAG);
  if (receipts == NULL) return STATUS_INSUFFICIENT_RESOURCES;
  KeInitializeSpinLock(&receipts->Lock);
  KeInitializeEvent(&receipts->Idle, NotificationEvent, TRUE);
  receipts->WorkItem = IoAllocateWorkItem(Context->PhysicalDeviceObject);
  if (receipts->WorkItem == NULL) {
    ExFreePoolWithTag(receipts, ADMISSION_POOL_TAG);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  Context->PagingReceipts = receipts;
  AdmissionQueueDdiStatus(Context);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID AdmissionPagingReceiptsStop(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_PAGING_RECEIPTS *receipts;
  LARGE_INTEGER timeout;
  KIRQL oldIrql;
  if (Context == NULL || Context->PagingReceipts == NULL) return;
  receipts = (ADMISSION_PAGING_RECEIPTS *)Context->PagingReceipts;
  KeAcquireSpinLock(&receipts->Lock, &oldIrql);
  InterlockedExchange(&receipts->Stopping, 1);
  KeReleaseSpinLock(&receipts->Lock, oldIrql);
  timeout.QuadPart = -20000000LL;
  /* A worker still running after 2 s keeps its storage (leaked, not freed). */
  if (KeWaitForSingleObject(&receipts->Idle, Executive, KernelMode, FALSE,
                            &timeout) != STATUS_SUCCESS)
    return;
  Context->PagingReceipts = NULL;
  IoFreeWorkItem(receipts->WorkItem);
  ExFreePoolWithTag(receipts, ADMISSION_POOL_TAG);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3Flush(
    ADMISSION_CONTEXT *Context, const ADMISSION_G3_FLUSH_RECEIPT *Receipt) {
  /* EXP996: called for every flush; only failures reach the registry. */
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL ||
      (NT_SUCCESS((NTSTATUS)Receipt->ResolveStatus) &&
       NT_SUCCESS((NTSTATUS)Receipt->BrokerStatus)))
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptFlush, Receipt);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3PagingFailure(
    ADMISSION_CONTEXT *Context,
    const ADMISSION_G3_PAGING_FAILURE *Failure) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Failure == NULL || Failure->Branch == 0u)
    return;
  /* Written (and flushed) by AdmissionPagingReceiptWorker. */
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptFailure, Failure);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3BrokerFailures(
    ADMISSION_CONTEXT *Context, const APPLE_AGX_GPUVA_V5_CLIENT *Client) {
  ADMISSION_G3_BROKER_FAILURES snapshot;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Client == NULL || Client->FailureCount == 0ULL ||
      Client->FailureCount == (ULONGLONG)InterlockedCompareExchange64(
          &Context->G3BrokerFailuresStaged, 0, 0))
    return;
  RtlZeroMemory(&snapshot, sizeof(snapshot));
  snapshot.Version = ADMISSION_G3_BROKER_FAILURES_VERSION;
  snapshot.Bytes = sizeof(snapshot);
  snapshot.FailureCount = Client->FailureCount;
  RtlCopyMemory(snapshot.Ring, Client->Failures, sizeof(snapshot.Ring));
  InterlockedExchange64(&Context->G3BrokerFailuresStaged,
                        (LONG64)snapshot.FailureCount);
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptBrokerFailures,
                              &snapshot);
}

/* One 16-byte receipt per adapter instance; never overwrite the first cause. */
_Use_decl_annotations_ void AdmissionRecordG3CopyQueryFailure(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  /* Only the successful first-claim owner calls this, after unlocking and
   * releasing the allocation reference. The completed snapshot is immutable. */
  if (Context == NULL || Context->G3CopyQueryFailureClaim != 2 ||
      Context->PhysicalDeviceObject == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3CopyQueryFailure", &Context->G3CopyQueryFailure,
      sizeof(Context->G3CopyQueryFailure));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG4DrawSnapshot(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedExchange(&Context->G4DrawSnapshotDirty, 0) == 0)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G4DrawSnapshot", &Context->G4DrawSnapshot,
      sizeof(Context->G4DrawSnapshot));
  WriteBinary(key, L"Wom1G4FwSnapshot", &Context->G4FwSnapshot,
      sizeof(Context->G4FwSnapshot));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3PteWait(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  ADMISSION_G3_PTE_WAIT_RECEIPT copy;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedExchange(&Context->G3PteWaitDirty, 0) == 0)
    return;
  RtlCopyMemory(&copy, &Context->G3PteWait, sizeof(copy));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3PteWait", &copy, sizeof(copy));
  ZwClose(key);
}

/* EXP997: once per adapter; the site is (file << 16) | line of the first
 * ADMISSION_G3_POISON of that process. */
_Use_decl_annotations_ void AdmissionRecordG3Poison(
    ADMISSION_CONTEXT *Context, ULONG Site, ULONG ProcessId,
    ULONG BrokerStatus) {
  HANDLE key = NULL;
  ULONG value[4];
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->G3PoisonClaim, 1, 0) != 0)
    return;
  value[0] = 2u; value[1] = Site; value[2] = ProcessId; value[3] = BrokerStatus;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3Poison", value, sizeof(value));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3LiveWait(
    ADMISSION_CONTEXT *Context, const ADMISSION_G3_LIVE_WAIT_ENTRY *Entry) {
  if (Context == NULL || Entry == NULL || Entry->Iterations == 0ULL) return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptLiveWait, Entry);
}

_Use_decl_annotations_ void AdmissionRecordG3PagingWait(
    ADMISSION_CONTEXT *Context) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      InterlockedCompareExchange(&Context->G3PagingWaitDirty, 0, 0) == 0)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptWait, NULL);
}

_Use_decl_annotations_ void AdmissionRecordG3LeafHistory(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || Context->G3LeafHistoryClaim != 2 ||
      Context->PhysicalDeviceObject == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3LeafHistory", &Context->G3LeafHistorySnapshot,
      sizeof(Context->G3LeafHistorySnapshot));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3CopyTransferFailure(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->G3CopyTransferFailureClaim,0,0) != 2)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  WriteBinary(key,L"Wom1G3CopyTransferFailure",&Context->G3CopyTransferFailure,
      sizeof(Context->G3CopyTransferFailure));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3PrivateFailure(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->G3PrivateFailureClaim,0,0) != 2)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE,KEY_SET_VALUE,&key))) return;
  WriteBinary(key,L"Wom1G3PrivateAcquireFailure",&Context->G3PrivateFailure,
      sizeof(Context->G3PrivateFailure));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

/* EXP1114 receipt-only: written after the G3 state lock is released, at most
 * every two seconds (the caller's snapshot gate); never flushed. */
_Use_decl_annotations_ void AdmissionRecordG3PrivateProcesses(
    ADMISSION_CONTEXT *Context, const ULONG *Values, ULONG Bytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || Bytes == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3PrivateProcs", Values, Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3NativeQueryRefusal(
    ADMISSION_CONTEXT *Context, const VOID *Receipt, ULONG Bytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL || Bytes == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3NativeQueryRefusal", Receipt, Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3PrivateHeaps(
    ADMISSION_CONTEXT *Context, const VOID *Values, ULONG Bytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || Bytes == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3PrivateHeaps", Values, Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3PrivatePressure(
    ADMISSION_CONTEXT *Context, const ULONG *Values, ULONG Bytes) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || Bytes == 0u || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3PrivatePressure", Values, Bytes);
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG3Reservation(
    ADMISSION_CONTEXT *Context, const ULONG *Values) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3Reserve", Values,
              ADMISSION_G3_RESERVE_RECEIPT_WORDS * sizeof(ULONG));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG2PresentArena(
    ADMISSION_CONTEXT *Context, const ULONG *Values) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G2PresentArena", Values,
              ADMISSION_G2_PRESENT_ARENA_RECEIPT_WORDS * sizeof(ULONG));
  ZwClose(key);
}

/* At most one registry write every 2 s: GDI draws continuously. */
_Use_decl_annotations_ void AdmissionRecordGdiJobs(ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  LARGE_INTEGER frequency;
  LONG64 now, last;
  ULONG values[1u + AdmissionGdiJobCounters], i;
  ULONG bounce[1u + AdmissionGdiBounceCounters];
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = Context->GdiJobsQpc;
  if ((last != 0 && now - last < 2 * frequency.QuadPart) ||
      InterlockedCompareExchange64(&Context->GdiJobsQpc, now, last) != last)
    return;
  values[0] = 2u;
  for (i = 0u; i < AdmissionGdiJobCounters; ++i)
    values[1u + i] = (ULONG)InterlockedCompareExchange(&Context->GdiJobs[i], 0, 0);
  bounce[0] = 1u;
  for (i = 0u; i < AdmissionGdiBounceCounters; ++i)
    bounce[1u + i] =
        (ULONG)InterlockedCompareExchange(&Context->GdiBounce[i], 0, 0);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1GdiJobs", values, sizeof(values));
  WriteBinary(key, L"Wom1GdiBounce", bounce, sizeof(bounce));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG2PresentPath(
    ADMISSION_CONTEXT *Context, const ULONG *Values) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Values == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G2PresentPath", Values,
              ADMISSION_G2_PRESENT_PATH_RECEIPT_WORDS * sizeof(ULONG));
  ZwClose(key);
}

/* Statics: one adapter instance, cleared at its start. A refusal detail can
 * mix two refusals that race; the counts cannot. */
static volatile LONG AdmissionPresentStagingCounts[
    AdmissionPresentStagingEventCount];
static ULONG AdmissionPresentStagingLast[
    3][ADMISSION_PRESENT_STAGING_LAST_WORDS];
static volatile LONGLONG AdmissionPresentStagingQpc;
C_ASSERT(AdmissionPresentStagingEventCount == 12);

_Use_decl_annotations_ void AdmissionNotePresentStaging(
    ADMISSION_CONTEXT *Context, ADMISSION_PRESENT_STAGING_EVENT Event,
    ULONG Reason, NTSTATUS Status, const ULONG *Detail, ULONG DetailCount) {
  ULONG values[ADMISSION_PRESENT_STAGING_RECEIPT_WORDS];
  LARGE_INTEGER frequency;
  LONGLONG now, last;
  LONG count;
  ULONG index, *refusal = NULL;
  HANDLE key = NULL;
  if ((ULONG)Event >= (ULONG)AdmissionPresentStagingEventCount) return;
  if (Event == AdmissionPresentStagingStart) {
    for (index = 0u; index < AdmissionPresentStagingEventCount; ++index)
      InterlockedExchange(&AdmissionPresentStagingCounts[index], 0);
    RtlZeroMemory(AdmissionPresentStagingLast,
                  sizeof(AdmissionPresentStagingLast));
  }
  count = InterlockedIncrement(&AdmissionPresentStagingCounts[Event]);
  if (Event == AdmissionPresentStagingDescribeRefused)
    refusal = AdmissionPresentStagingLast[0];
  else if (Event == AdmissionPresentStagingBltRefused)
    refusal = AdmissionPresentStagingLast[1];
  else if (Event == AdmissionPresentStagingSkipped ||
           Event == AdmissionPresentStagingCopyFailed)
    refusal = AdmissionPresentStagingLast[2];
  if (refusal != NULL) {
    refusal[0] = Reason;
    refusal[1] = (ULONG)Status;
    for (index = 0u; index < ADMISSION_PRESENT_STAGING_LAST_WORDS - 2u; ++index)
      refusal[2u + index] =
          Detail != NULL && index < DetailCount ? Detail[index] : 0u;
  }
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = AdmissionPresentStagingQpc;
  if (count != 1 && last && now - last < 2 * frequency.QuadPart) return;
  if (InterlockedCompareExchange64(&AdmissionPresentStagingQpc, now, last) !=
          last && count != 1)
    return;
  RtlZeroMemory(values, sizeof(values));
  values[0] = 1u;
  values[1] = Context->PresentStagingOff ? 1u : 0u;
  values[2] = (ULONG)now;
  values[3] = (ULONG)((ULONGLONG)now >> 32);
  for (index = 0u; index < AdmissionPresentStagingEventCount; ++index)
    values[4u + index] = (ULONG)InterlockedCompareExchange(
        &AdmissionPresentStagingCounts[index], 0, 0);
  RtlCopyMemory(&values[16], AdmissionPresentStagingLast,
                sizeof(AdmissionPresentStagingLast));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1PresentStaging", values, sizeof(values));
  ZwClose(key);
}

/* Statics as above: one adapter instance, cleared at its start. */
static volatile LONG AdmissionGdiCounts[AdmissionGdiEventCount]
                                       [ADMISSION_GDI_TYPES];
static volatile LONG AdmissionGdiGroups[2];
static volatile LONGLONG AdmissionGdiLive[3], AdmissionGdiHigh[3];
static ULONG AdmissionGdiLastSurface[6], AdmissionGdiLastPresent[10];
static volatile LONGLONG AdmissionGdiQpc;

_Use_decl_annotations_ void AdmissionNoteGdiGroup(BOOLEAN Mapped) {
  InterlockedIncrement(&AdmissionGdiGroups[Mapped ? 0 : 1]);
}

_Use_decl_annotations_ void AdmissionNoteGdiSurface(
    ADMISSION_CONTEXT *Context, ADMISSION_GDI_EVENT Event, ULONG Type,
    ULONG Segment, ULONGLONG Bytes, NTSTATUS Status, const ULONG *Detail,
    ULONG DetailCount) {
  ULONG values[ADMISSION_GDI_RECEIPT_WORDS];
  LARGE_INTEGER frequency;
  LONGLONG now, last, live, high;
  LONG count = 1;
  ULONG index, kind;
  BOOLEAN urgent = FALSE;
  HANDLE key = NULL;
  if ((ULONG)Event >= (ULONG)AdmissionGdiEventCount) return;
  if (Event == AdmissionGdiStart) {
    for (index = 0u; index < AdmissionGdiEventCount; ++index)
      for (kind = 0u; kind < ADMISSION_GDI_TYPES; ++kind)
        InterlockedExchange(&AdmissionGdiCounts[index][kind], 0);
    for (index = 0u; index < 3u; ++index) {
      InterlockedExchange64(&AdmissionGdiLive[index], 0);
      InterlockedExchange64(&AdmissionGdiHigh[index], 0);
    }
    InterlockedExchange(&AdmissionGdiGroups[0], 0);
    InterlockedExchange(&AdmissionGdiGroups[1], 0);
    RtlZeroMemory(AdmissionGdiLastSurface, sizeof(AdmissionGdiLastSurface));
    RtlZeroMemory(AdmissionGdiLastPresent, sizeof(AdmissionGdiLastPresent));
    urgent = TRUE;
  } else {
    kind = Type - 1u;
    if (Event < AdmissionGdiPresentBuilt && kind >= ADMISSION_GDI_TYPES)
      return;
    if (Event >= AdmissionGdiPresentBuilt) kind = 0u;
    count = InterlockedIncrement(&AdmissionGdiCounts[Event][kind]);
  }
  if ((Event == AdmissionGdiCreated || Event == AdmissionGdiDestroyed) &&
      Segment - 1u < 3u) {
    const LONGLONG change =
        Event == AdmissionGdiCreated ? (LONGLONG)Bytes : -(LONGLONG)Bytes;
    live = InterlockedExchangeAdd64(&AdmissionGdiLive[Segment - 1u], change) +
           change;
    high = AdmissionGdiHigh[Segment - 1u];
    while (live > high) {
      last = InterlockedCompareExchange64(&AdmissionGdiHigh[Segment - 1u],
                                          live, high);
      if (last == high) break;
      high = last;
    }
  }
  if (Event == AdmissionGdiRefused) {
    for (index = 0u; index < 6u; ++index)
      AdmissionGdiLastSurface[index] =
          Detail != NULL && index < DetailCount ? Detail[index] : 0u;
    AdmissionGdiLastSurface[0] = Type;
    AdmissionGdiLastSurface[4] = (ULONG)Status;
    urgent = TRUE;
  }
  if (Event == AdmissionGdiPresentRefused ||
      Event == AdmissionGdiPresentSkipped ||
      Event == AdmissionGdiPresentFailed) {
    AdmissionGdiLastPresent[0] = Segment; /* the reason */
    AdmissionGdiLastPresent[1] = (ULONG)Status;
    for (index = 0u; index < 8u; ++index)
      AdmissionGdiLastPresent[2u + index] =
          Detail != NULL && index < DetailCount ? Detail[index] : 0u;
  }
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = AdmissionGdiQpc;
  /* A refusal repeats per surface: urgent only while they are few. */
  if (urgent && count > 16) urgent = FALSE;
  if (count != 1 && !urgent && last && now - last < 2 * frequency.QuadPart)
    return;
  if (InterlockedCompareExchange64(&AdmissionGdiQpc, now, last) != last &&
      count != 1 && !urgent)
    return;
  RtlZeroMemory(values, sizeof(values));
  values[0] = 1u;
  values[1] = (Context->GdiAccelRequested ? 1u : 0u) |
              (Context->GdiAccel ? 2u : 0u);
  values[2] = (ULONG)now;
  values[3] = (ULONG)((ULONGLONG)now >> 32);
  for (index = 0u; index < ADMISSION_GDI_TYPES; ++index) {
    values[4u + 4u * index] = (ULONG)AdmissionGdiCounts[AdmissionGdiDescribed][index];
    values[5u + 4u * index] = (ULONG)AdmissionGdiCounts[AdmissionGdiCreated][index];
    values[6u + 4u * index] = (ULONG)AdmissionGdiCounts[AdmissionGdiRefused][index];
    values[7u + 4u * index] = values[5u + 4u * index] -
        (ULONG)AdmissionGdiCounts[AdmissionGdiDestroyed][index];
  }
  for (index = 0u; index < 3u; ++index) {
    live = AdmissionGdiLive[index];
    high = AdmissionGdiHigh[index];
    RtlCopyMemory(&values[24u + 2u * index], &live, sizeof(live));
    RtlCopyMemory(&values[30u + 2u * index], &high, sizeof(high));
  }
  values[36] = (ULONG)AdmissionGdiGroups[0];
  values[37] = (ULONG)AdmissionGdiGroups[1];
  for (index = 0u; index < 6u; ++index)
    values[38u + index] =
        (ULONG)AdmissionGdiCounts[AdmissionGdiPresentBuilt + index][0];
  RtlCopyMemory(&values[44], AdmissionGdiLastSurface,
                sizeof(AdmissionGdiLastSurface));
  RtlCopyMemory(&values[50], AdmissionGdiLastPresent,
                sizeof(AdmissionGdiLastPresent));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1GdiSurface", values, sizeof(values));
  ZwClose(key);
}
C_ASSERT(AdmissionGdiPresentFailed - AdmissionGdiPresentBuilt == 5);

static volatile LONGLONG AdmissionLocalChargeQpc;

_Use_decl_annotations_ void AdmissionRecordLocalCharge(
    ADMISSION_CONTEXT *Context, BOOLEAN Now) {
  ULONG values[ADMISSION_LOCAL_CHARGE_RECEIPT_WORDS];
  ULONGLONG wide[7];
  LARGE_INTEGER frequency;
  LONGLONG now, last;
  HANDLE key = NULL;
  KIRQL irql;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = AdmissionLocalChargeQpc;
  if (!Now && last && now - last < 2 * frequency.QuadPart) return;
  if (InterlockedCompareExchange64(&AdmissionLocalChargeQpc, now, last) !=
          last && !Now)
    return;
  RtlZeroMemory(values, sizeof(values));
  values[0] = 1u;
  values[1] = Context->LocalChargeOff ? 1u : 0u;
  values[2] = (ULONG)now;
  values[3] = (ULONG)((ULONGLONG)now >> 32);
  wide[0] = AdmissionMemoryVidMmLocalBytes(&Context->Memory);
  KeAcquireSpinLock(&Context->LocalChargeLock, &irql);
  wide[1] = Context->LocalCharge.HighBytes;
  wide[2] = Context->LocalCharge.HighProcess;
  wide[3] = Context->LocalCharge.HighPrimaryBytes;
  wide[4] = Context->LocalCharge.HighPrimaryProcess;
  wide[5] = Context->LocalCharge.PoolBytes;
  wide[6] = Context->LocalCharge.FallbackBytes;
  values[18] = Context->LocalCharge.Refusals;
  values[19] = Context->LocalCharge.Uncounted;
  values[20] = Context->LocalCharge.PoolCount;
  values[21] = Context->LocalCharge.FallbackCount;
  KeReleaseSpinLock(&Context->LocalChargeLock, irql);
  RtlCopyMemory(&values[4], wide, sizeof(wide));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1LocalCharge", values, sizeof(values));
  ZwClose(key);
}

static volatile LONG AdmissionG2PresentDdiCalls, AdmissionG2PresentDdiRefused;
static volatile LONGLONG AdmissionG2PresentDdiQpc;

/* One endpoint of the receipt: open reason (as AdmissionPresentOpen sees the
 * handle: 0 ours, 1 none, 2 another object), description type, format,
 * width, height, pitch, CPU-visible, GPU VA low and high. */
static void AdmissionG2PresentDdiEndpoint(ADMISSION_DEVICE *Device,
    const DXGK_PRESENTALLOCATIONINFO *Info, ULONG *Out) {
  const ADMISSION_OPEN_ALLOCATION *opened =
      (const ADMISSION_OPEN_ALLOCATION *)Info->hDeviceSpecificAllocation;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  Out[7] = (ULONG)Info->AllocationVirtualAddress;
  Out[8] = (ULONG)(Info->AllocationVirtualAddress >> 32);
  if (opened == NULL) { Out[0] = 1u; return; }
  if (opened->Magic != ADMISSION_OPEN_ALLOCATION_MAGIC ||
      opened->Device != Device || opened->Allocation == NULL ||
      opened->Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC) {
    Out[0] = 2u;
    return;
  }
  description = &opened->Allocation->Description;
  Out[1] = description->Type;
  Out[2] = description->Format;
  Out[3] = description->Width;
  Out[4] = description->Height;
  Out[5] = description->Pitch;
  Out[6] = description->CpuVisible;
}

_Use_decl_annotations_ void AdmissionRecordG2PresentDdi(
    ADMISSION_CONTEXT *Context, ADMISSION_DEVICE *Device, HANDLE RenderContext,
    const DXGKARG_PRESENT *Present, NTSTATUS Status) {
  ULONG values[ADMISSION_G2_PRESENT_DDI_RECEIPT_WORDS];
  LARGE_INTEGER frequency;
  LONGLONG now, last;
  LONG calls, refused = 0;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Device == NULL || Present == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  calls = InterlockedIncrement(&AdmissionG2PresentDdiCalls);
  if (!NT_SUCCESS(Status))
    refused = InterlockedIncrement(&AdmissionG2PresentDdiRefused);
  /* The first call and the first refusal now, then at most every 2 s. */
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = AdmissionG2PresentDdiQpc;
  if (calls != 1 && refused != 1 && last && now - last < 2 * frequency.QuadPart)
    return;
  if (InterlockedCompareExchange64(&AdmissionG2PresentDdiQpc, now, last) != last)
    return;
  RtlZeroMemory(values, sizeof(values));
  values[0] = 1u;
  values[1] = (ULONG)calls;
  values[2] = (ULONG)InterlockedCompareExchange(&AdmissionG2PresentDdiRefused, 0, 0);
  values[3] = (ULONG)Status;
  values[4] = Present->Flags.Value;
  values[5] = HandleToULong(PsGetCurrentProcessId());
  if (RenderContext != NULL &&
      ((ADMISSION_RENDER_CONTEXT *)RenderContext)->Object.Magic ==
          ADMISSION_OBJECT_CONTEXT_MAGIC)
    values[6] = ((ADMISSION_RENDER_CONTEXT *)RenderContext)->Object.Flags;
  if (Present->pAllocationInfo != NULL) {
    AdmissionG2PresentDdiEndpoint(Device,
        &Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX], &values[7]);
    AdmissionG2PresentDdiEndpoint(Device,
        &Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX], &values[16]);
  }
  RtlCopyMemory(&values[25], &Present->SrcRect, sizeof(RECT));
  RtlCopyMemory(&values[29], &Present->DstRect, sizeof(RECT));
  values[33] = Present->SubRectCnt;
  if (Present->pDstSubRects != NULL && Present->SubRectCnt != 0u)
    RtlCopyMemory(&values[34], &Present->pDstSubRects[0], sizeof(RECT));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G2PresentDdi", values, sizeof(values));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordG4SubmitFailure(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  struct _ADMISSION_G4_SUBMIT_FAILURE snapshot;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->G4SubmitFailureClaim, 0, 0) != 2)
    return;
  snapshot = Context->G4SubmitFailure;
  if (snapshot.Version != 4u || snapshot.Bytes != sizeof(snapshot)) return;
  snapshot.TotalFailures = (ULONG)InterlockedCompareExchange(
      &Context->G4SubmitFailureCount, 0, 0);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G4SubmitFailure", &snapshot, sizeof(snapshot));
  /* EXP1901N: the backend image at the first Bind refusal */
  if (InterlockedCompareExchange(&Context->G4BindRefusalClaim, 0, 0) == 2)
    WriteBinary(key, L"Wom1G4BindRefusal", &Context->G4BindRefusal,
                sizeof(Context->G4BindRefusal));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

/* Publish the preflight and BeginJob refusals (render_g4_refusal.h) when
 * there are new ones. Only the export worker calls this. */
_Use_decl_annotations_ void AdmissionRecordG4Refusals(
    ADMISSION_CONTEXT *Context) {
  ULONG i;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  for (i = 0u; i < 2u; ++i) {
    struct _ADMISSION_G4_REFUSAL_SLOT *slot =
        i == 0u ? &Context->G4PreflightRefusal : &Context->G4BeginRefusal;
    const LONG count = InterlockedCompareExchange(&slot->Count, 0, 0);
    ADMISSION_G4_REFUSAL snapshot;
    HANDLE key = NULL;
    if (count == slot->Written ||
        InterlockedCompareExchange(&slot->Claim, 0, 0) != 2)
      continue;
    snapshot = slot->First;
    snapshot.Total = (ULONG)count;
    snapshot.WrittenMs = (ULONG)(KeQueryInterruptTime() / 10000ull);
    if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
            Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
            KEY_SET_VALUE, &key)))
      return;
    WriteBinary(key, i == 0u ? L"Wom1G4PreflightRefusal" :
                               L"Wom1G4BeginRefusal",
                &snapshot, sizeof(snapshot));
    (void)ZwFlushKey(key);
    ZwClose(key);
    slot->Written = count;
  }
}

/* EXP1210 receipt-only: publish the preemption/submission overlap counters
 * (PASSIVE, from the correlation export worker) when they changed. */
_Use_decl_annotations_ void AdmissionRecordG4PreemptOverlap(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  struct _ADMISSION_G4_PREEMPT_OVERLAP snapshot;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedExchange(&Context->G4PreemptOverlapDirty, 0) == 0)
    return;
  snapshot = Context->G4PreemptOverlap;
  snapshot.Version = 1u;
  snapshot.Bytes = sizeof(snapshot);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1G4PreemptOverlap", &snapshot, sizeof(snapshot));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3UnpublishedGroups(
    ADMISSION_CONTEXT *Context, const ULONGLONG *Counts) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Counts == NULL)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptUnpublished, Counts);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3Leaf64KPtes(
    ADMISSION_CONTEXT *Context, const ULONGLONG *Counts) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Counts == NULL)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptLeaf64K, Counts);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3SystemGroups(
    ADMISSION_CONTEXT *Context, const ULONGLONG *Counts) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Counts == NULL)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptSystemGroups,
                              Counts);
}

_Use_decl_annotations_ void AdmissionRecordM2PoolDemand(
    ADMISSION_CONTEXT *Context, const ADMISSION_POOL_DEMAND_RECEIPT *Receipt) {
  if (Context == NULL || Receipt == NULL) return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptPoolDemand,
                              Receipt);
}

/* POOL-PROBE: called once per boot under the pool fast mutex (APC_LEVEL);
 * staging takes only the receipts spin lock and queues the work item. */
_Use_decl_annotations_ void AdmissionRecordM2PoolAllocProbe(
    ADMISSION_CONTEXT *Context, const ADMISSION_POOL_ALLOC_PROBE_RECEIPT *Receipt) {
  if (Context == NULL || Receipt == NULL) return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptAllocProbe,
                              Receipt);
}

_Use_decl_annotations_ void AdmissionRecordGpuvaG3SystemShapes(
    ADMISSION_CONTEXT *Context, const ADMISSION_G3_SYSTEM_SHAPE *Shapes) {
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Shapes == NULL)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptSystemShapes,
                              Shapes);
}
void AdmissionRecordG4OmittedLeaves(ADMISSION_CONTEXT *Context,
                                   const ADMISSION_OMITTED_LEAVES *Receipt) {
  if (!Context || !Receipt) return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptOmittedLeaves, Receipt);
}
_Use_decl_annotations_ void AdmissionRecordG3NativePteRefusal(
    ADMISSION_CONTEXT *Context, const ADMISSION_NATIVE_PTE_REFUSAL *Receipt) {
  /* Called under the G3 state lock from UpdatePageTable: staging only. */
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Receipt == NULL || Receipt->Version != ADMISSION_NATIVE_PTE_REFUSAL_VERSION)
    return;
  AdmissionPagingReceiptStage(Context, AdmissionPagingReceiptNativePteRefusal,
                              Receipt);
}

#endif

_Use_decl_annotations_ void AdmissionRecordPresentTransfer(
    ADMISSION_CONTEXT *Context, UINT Fence, const VOID *Command, UINT Bytes,
    ULONGLONG BytesCopied, NTSTATUS Status) {
  ADMISSION_PRESENT_BLT_COMMAND command;
  ADMISSION_PRESENT_TRANSFER_RECEIPT *receipt;
  if (!AdmissionPresentBltValidate(Command, Bytes, 1, &command) ||
      InterlockedCompareExchange(&Context->PresentTransferState, 1, 0) != 0)
    return;
  receipt = &Context->PresentTransferReceipt;
  RtlZeroMemory(receipt, sizeof(*receipt));
  receipt->Version = 1u;
  receipt->Bytes = sizeof(*receipt);
  receipt->Fence = Fence;
  receipt->Status = (ULONG)Status;
  receipt->BytesCopied = BytesCopied;
  receipt->SourceLocation = command.SourceLocation;
  receipt->DestinationLocation = command.DestinationLocation;
  receipt->ContextToken = command.ContextToken;
  receipt->Width = command.DestinationRect.Right - command.DestinationRect.Left;
  receipt->Height = command.DestinationRect.Bottom - command.DestinationRect.Top;
  InterlockedExchange(&Context->PresentTransferState, 2);
}

_Use_decl_annotations_ void AdmissionFlushPresentTransfer(ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->PresentTransferState, 5, 4) != 4)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1PresentTransferReceipt", &Context->PresentTransferReceipt,
                sizeof(Context->PresentTransferReceipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1PresentTransferReceipt", &Context->PresentTransferReceipt,
                sizeof(Context->PresentTransferReceipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ void AdmissionRecordPresent(
    ADMISSION_DEVICE *Device, const DXGKARG_PRESENT *Present,
    ULONG Branch, NTSTATUS Status) {
  ADMISSION_PRESENT_RECEIPT receipt;
  ADMISSION_CONTEXT *context = NULL;
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL || NT_SUCCESS(Status) ||
      InterlockedCompareExchange(&AdmissionPresentReceiptClaimed, 1, 0) != 0)
    return;
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 1u;
  receipt.Bytes = sizeof(receipt);
  receipt.Branch = Branch;
  receipt.Status = (ULONG)Status;
  receipt.Irql = KeGetCurrentIrql();
  receipt.DevicePresent = Device != NULL;
  receipt.ArgsPresent = Present != NULL;
  if (Present != NULL) {
    receipt.Flags = Present->Flags.Value;
    receipt.DmaSize = Present->DmaSize;
    receipt.DmaPrivateSize = Present->DmaBufferPrivateDataSize;
    receipt.PatchListSize = Present->PatchLocationListOutSize;
    receipt.Multipass = Present->MultipassOffset;
    receipt.Color = Present->Color;
    receipt.SubrectCount = Present->SubRectCnt;
    receipt.FlipInterval = Present->FlipInterval;
    receipt.NumSrc = Present->NumSrcAllocations;
    receipt.NumDst = Present->NumDstAllocations;
    receipt.DriverPrivateSize = Present->PrivateDriverDataSize;
    receipt.DmaBufferPresent = Present->pDmaBuffer != NULL;
    receipt.DmaPrivatePresent = Present->pDmaBufferPrivateData != NULL;
    receipt.AllocationInfoPresent = Present->pAllocationInfo != NULL;
    receipt.DriverPrivatePresent = Present->pPrivateDriverData != NULL;
    receipt.SubrectPresent = Present->pDstSubRects != NULL;
    receipt.DmaSegment = Present->DmaBufferSegmentId;
    receipt.DmaPhysical = Present->DmaBufferPhysicalAddress.QuadPart;
    receipt.DmaGpuVirtual = Present->DmaBufferGpuVirtualAddress;
    receipt.SrcRect = Present->SrcRect;
    receipt.DstRect = Present->DstRect;
    if (Present->pDstSubRects != NULL && Present->SubRectCnt != 0u)
      receipt.FirstSubrect = Present->pDstSubRects[0];
  }
  /* The receipt never follows the reserved allocation-info union or alters
   * command/output buffers. Device has already been resolved by the DDI. */
  if (Device != NULL && Device->Object.Adapter != NULL &&
      Device->Object.Adapter->Magic == ADMISSION_OBJECT_ADAPTER_MAGIC)
    context = CONTAINING_RECORD(Device->Object.Adapter,
                                ADMISSION_CONTEXT, ObjectAdapter);
  if (context != NULL && context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1PresentReceipt", &receipt, sizeof(receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1PresentReceipt", &receipt, sizeof(receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ void AdmissionRecordPresentOpenFailure(
    ADMISSION_DEVICE *Device, HANDLE Context, const DXGKARG_PRESENT *Present,
    const ADMISSION_PRESENT_OPEN_ENDPOINT *Source,
    const ADMISSION_PRESENT_OPEN_ENDPOINT *Destination) {
  ADMISSION_PRESENT_OPEN_FAILURE_RECEIPT receipt;
  ADMISSION_CONTEXT *adapter;
  MM_COPY_ADDRESS copySource;
  SIZE_T copied;
  ULONGLONG candidate;
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (Device == NULL || Present == NULL || Source == NULL ||
      Destination == NULL || Device->Object.Adapter == NULL ||
      Device->Object.Adapter->Magic != ADMISSION_OBJECT_ADAPTER_MAGIC ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&AdmissionPresentOpenFailureClaimed, 1, 0) != 0)
    return;
  adapter = CONTAINING_RECORD(Device->Object.Adapter,
                             ADMISSION_CONTEXT, ObjectAdapter);
  RtlZeroMemory(&receipt, sizeof(receipt));
  receipt.Version = 2u;
  receipt.Bytes = sizeof(receipt);
  receipt.Status = (ULONG)STATUS_INVALID_HANDLE;
  receipt.Flags = Present->Flags.Value;
  receipt.NumSrc = Present->NumSrcAllocations;
  receipt.NumDst = Present->NumDstAllocations;
  receipt.PatchListSize = Present->PatchLocationListOutSize;
  receipt.ContextToken = (ULONGLONG)(ULONG_PTR)Context;
  receipt.DeviceToken = (ULONGLONG)(ULONG_PTR)Device;
  receipt.AllocationListToken =
      (ULONGLONG)(ULONG_PTR)Present->pAllocationList;
  receipt.DmaGpuVirtualAddress = Present->DmaBufferGpuVirtualAddress;
  receipt.Pid = HandleToULong(PsGetCurrentProcessId());
  receipt.Irql = KeGetCurrentIrql();
  if (Context != NULL &&
      ((ADMISSION_RENDER_CONTEXT *)Context)->Object.Magic ==
          ADMISSION_OBJECT_CONTEXT_MAGIC)
    receipt.ContextFlags =
        ((ADMISSION_RENDER_CONTEXT *)Context)->Object.Flags;
  receipt.Source = *Source;
  receipt.Destination = *Destination;
  if (Present->pAllocationList != NULL) {
    RtlZeroMemory(&copySource, sizeof(copySource));
    copySource.VirtualAddress = Present->pAllocationList;
    copied = 0u;
    receipt.RawCopyStatus = (ULONG)MmCopyMemory(receipt.RawList, copySource,
        sizeof(receipt.RawList), MM_COPY_MEMORY_VIRTUAL, &copied);
    receipt.RawBytes = (ULONG)copied;
    if (copied >= 72u) {
      RtlCopyMemory(&candidate, receipt.RawList + 32u, sizeof(candidate));
      if (candidate != 0ULL) {
        copySource.VirtualAddress = (PVOID)(ULONG_PTR)candidate;
        copied = 0u;
        receipt.SourceMagicCopyStatus = (ULONG)MmCopyMemory(
            &receipt.SourceMagic, copySource, sizeof(receipt.SourceMagic),
            MM_COPY_MEMORY_VIRTUAL, &copied);
        receipt.SourceMagicBytes = (ULONG)copied;
      }
      RtlCopyMemory(&candidate, receipt.RawList + 64u, sizeof(candidate));
      if (candidate != 0ULL) {
        copySource.VirtualAddress = (PVOID)(ULONG_PTR)candidate;
        copied = 0u;
        receipt.DestinationMagicCopyStatus = (ULONG)MmCopyMemory(
            &receipt.DestinationMagic, copySource,
            sizeof(receipt.DestinationMagic), MM_COPY_MEMORY_VIRTUAL, &copied);
        receipt.DestinationMagicBytes = (ULONG)copied;
      }
    }
  }
  if (adapter->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(adapter->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1PresentOpenFailure", &receipt, sizeof(receipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1PresentOpenFailure", &receipt, sizeof(receipt));
    ZwClose(key);
  }
}

_Use_decl_annotations_ void AdmissionFlushSourceAddressReceipt(
    ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  OBJECT_ATTRIBUTES attributes;
  UNICODE_STRING servicePath;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->SourceAddressReceiptState, 3, 2) != 2)
    return;
  if (Context->PhysicalDeviceObject != NULL &&
      NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1SourceAddressReceipt", &Context->SourceAddressReceipt,
                sizeof(Context->SourceAddressReceipt));
    ZwClose(key);
  }
  RtlInitUnicodeString(&servicePath,
      L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
  InitializeObjectAttributes(&attributes, &servicePath,
      OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  if (NT_SUCCESS(ZwOpenKey(&key, KEY_SET_VALUE, &attributes))) {
    WriteBinary(key, L"Wom1SourceAddressReceipt", &Context->SourceAddressReceipt,
                sizeof(Context->SourceAddressReceipt));
    ZwClose(key);
  }
}

/* After every traced display DDI and with the periodic Set3 receipt: a wake
 * may flip and be shown without another display DDI (EXP3273). */
static void AdmissionWriteHiddenSource(ADMISSION_CONTEXT *Context, HANDLE Key) {
  ADMISSION_HIDDEN_SOURCE_RECEIPT hidden;
  RtlCopyMemory(&hidden, (const VOID *)&Context->HiddenSource, sizeof(hidden));
  hidden.Version = ADMISSION_HIDDEN_SOURCE_RECEIPT_VERSION;
  hidden.Bytes = (LONG)sizeof(hidden);
  WriteBinary(Key, L"Wom1HiddenSourceReceipt", &hidden, sizeof(hidden));
}

/* rc110: Wom1DisplayModesReceipt, after every traced display DDI. */
_Use_decl_annotations_ void AdmissionRecordDisplayModes(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_MODES_RECEIPT snapshot;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)&Context->DisplayModes,
                sizeof(snapshot));
  snapshot.Version = (LONG)ADMISSION_DISPLAY_MODES_RECEIPT_VERSION;
  snapshot.Bytes = (LONG)sizeof(snapshot);
  snapshot.BuildSwitch = (LONG)ADMISSION_DISPLAY_SCALED_MODES;
  {
    ULONG abi = 0u, caps = 0u;
    AdmissionScanoutBrokerInfo(Context, &abi, &caps);
    snapshot.BrokerAbi = (LONG)abi;
    snapshot.BrokerCaps = (LONG)caps;
    snapshot.ScaledModes = AdmissionScanoutScaledModes(Context) ? 1 : 0;
  }
  snapshot.CommittedWidth = (LONG)Context->CommittedWidth;
  snapshot.CommittedHeight = (LONG)Context->CommittedHeight;
  snapshot.CommittedStride = (LONG)Context->CommittedStride;
  snapshot.CommittedFormat = (LONG)Context->CommittedFormat;
  snapshot.CommittedScaling = (LONG)Context->CommittedScaling;
  snapshot.SourceVisible = Context->SourceVisible ? 1 : 0;
  snapshot.DisplayActive = Context->DisplayActive ? 1 : 0;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1DisplayModesReceipt", &snapshot, sizeof(snapshot));
  AdmissionWriteHiddenSource(Context, key);
  ZwClose(key);
  AdmissionRecordMpo(Context);
}

/* S2-1b: Wom1MpoGateReceipt, written whatever the switch. */
_Use_decl_annotations_ LONGLONG AdmissionMpoGateQpc(ADMISSION_CONTEXT *Context) {
  LARGE_INTEGER frequency;
  LARGE_INTEGER now = KeQueryPerformanceCounter(&frequency);
  if (Context != NULL)
    Context->MpoGate.QpcFrequency = frequency.QuadPart;
  return now.QuadPart;
}

_Use_decl_annotations_ void AdmissionRecordMpoGate(ADMISSION_CONTEXT *Context) {
  ADMISSION_MPO_GATE_RECEIPT snapshot;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)&Context->MpoGate, sizeof(snapshot));
  snapshot.Version = (LONG)ADMISSION_MPO_GATE_RECEIPT_VERSION;
  snapshot.Bytes = (LONG)sizeof(snapshot);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1MpoGateReceipt", &snapshot, sizeof(snapshot));
  ZwClose(key);
}

/* S2: Wom1MpoReceipt.  Nothing is written unless the Wom1MpoTwoPlanes
 * switch was set at StartDevice (Mpo.Version is then nonzero). */
_Use_decl_annotations_ void AdmissionRecordMpo(ADMISSION_CONTEXT *Context) {
  ADMISSION_MPO_RECEIPT snapshot;
  HANDLE key = NULL;
  AdmissionRecordMpoGate(Context);
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->Mpo.Version, 0, 0) == 0)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)&Context->Mpo, sizeof(snapshot));
  snapshot.Version = (LONG)ADMISSION_MPO_RECEIPT_VERSION;
  snapshot.Bytes = (LONG)sizeof(snapshot);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1MpoReceipt", &snapshot, sizeof(snapshot));
  AdmissionWriteHiddenSource(Context, key);
  /* HOLD-2: the timing ring, written in place (receipt-only; an entry being
   * written at the same time may be torn, the decoder skips Kind 0). */
  WriteBinary(key, L"Wom1MpoTiming", (const VOID *)&Context->MpoTiming,
              sizeof(Context->MpoTiming));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordQueryInterface(
    ADMISSION_CONTEXT *Context, const QUERY_INTERFACE *Query,
    NTSTATUS Status) {
  ADMISSION_QUERY_INTERFACE_RECEIPT *receipt;
  ADMISSION_QUERY_INTERFACE_RECEIPT snapshot;
  ADMISSION_QUERY_INTERFACE_RECORD *record;
  HANDLE key = NULL;
  LONG order;

  if (Context == NULL)
    return;
  receipt = &Context->QueryInterfaceReceipt;
  order = InterlockedIncrement(&receipt->Calls);
  if (Query == NULL || Query->InterfaceType == NULL)
    InterlockedIncrement(&receipt->NullArguments);
  if (order > 0 && (ULONG)order <= ADMISSION_QUERY_INTERFACE_RECORDS) {
    record = &receipt->Records[(ULONG)order - 1u];
    RtlZeroMemory(record, sizeof(*record));
    if (Query != NULL) {
      if (Query->InterfaceType != NULL)
        record->InterfaceType = *Query->InterfaceType;
      record->Size = Query->Size;
      record->Version = Query->Version;
      record->DeviceUid = Query->DeviceUid;
    }
    record->Status = (LONG)Status;
    record->Order = (ULONG)order;
    InterlockedIncrement(&receipt->Recorded);
  }
  if (Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)receipt, sizeof(snapshot));
  snapshot.Version = (LONG)ADMISSION_QUERY_INTERFACE_RECEIPT_VERSION;
  snapshot.Bytes = (LONG)sizeof(snapshot);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1QueryInterface", &snapshot, sizeof(snapshot));
  ZwClose(key);
}

/* C1 step 3: Wom1Brightness (receipt only). */
_Use_decl_annotations_ void AdmissionRecordBrightness(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_BRIGHTNESS_RECEIPT snapshot;
  HANDLE key = NULL;

  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)&Context->Brightness.Receipt,
                sizeof(snapshot));
  snapshot.Version = (LONG)ADMISSION_BRIGHTNESS_RECEIPT_VERSION;
  snapshot.Bytes = (LONG)sizeof(snapshot);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1BrightnessReceipt", &snapshot, sizeof(snapshot));
  ZwClose(key);
}

/* EXP2357 (a): Set3 never persists Wom1MpoReceipt and in a healthy boot no
 * VidPn DDI runs after startup, so the registry snapshot froze (Set3Calls /
 * V2Presents 138) while the live counters kept counting.  DxgkDdiPresent is
 * PASSIVE_LEVEL and runs for every DWM flip: publish from there at most once
 * a second.  Receipt-only; nothing is written without the switch. */
_Use_decl_annotations_ void AdmissionRecordMpoPeriodic(
    ADMISSION_CONTEXT *Context) {
  LONG64 now;
  LONG64 last;
  if (Context == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      InterlockedCompareExchange(&Context->Mpo.Version, 0, 0) == 0)
    return;
  now = (LONG64)KeQueryInterruptTime();
  last = InterlockedCompareExchange64(&Context->MpoPublishTime100ns, 0, 0);
  if (now - last < 10000000LL ||
      InterlockedCompareExchange64(&Context->MpoPublishTime100ns, now, last) !=
          last)
    return;
  AdmissionRecordMpo(Context);
}

static IO_WORKITEM_ROUTINE AdmissionMpoPublishWorker;
static VOID AdmissionMpoPublishWorker(_In_ PDEVICE_OBJECT DeviceObject,
                                      _In_opt_ PVOID Parameter) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Parameter;
  UNREFERENCED_PARAMETER(DeviceObject);
  if (context == NULL) return;
  InterlockedIncrement(&context->Mpo.PublishWorkerRuns);
  AdmissionRecordMpoPeriodic(context);
  InterlockedExchange(&context->MpoPublishQueued, 0);
  KeSetEvent(&context->MpoPublishIdle, IO_NO_INCREMENT, FALSE);
}

/* DISPATCH_LEVEL: hand the request to the work item, or drop it while
 * scan-out stops (the item is gone). */
static VOID AdmissionMpoPublishKick(ADMISSION_CONTEXT *Context) {
  PIO_WORKITEM work = (PIO_WORKITEM)InterlockedCompareExchangePointer(
      (PVOID volatile *)&Context->MpoPublishWork, NULL, NULL);
  if (work == NULL) {
    InterlockedExchange(&Context->MpoPublishQueued, 0);
    return;
  }
  KeClearEvent(&Context->MpoPublishIdle);
  IoQueueWorkItem(work, AdmissionMpoPublishWorker, DelayedWorkQueue, Context);
}

static KDEFERRED_ROUTINE AdmissionMpoPublishDpcRoutine;
static VOID AdmissionMpoPublishDpcRoutine(_In_ PKDPC Dpc,
                                          _In_opt_ PVOID DeferredContext,
                                          _In_opt_ PVOID Argument1,
                                          _In_opt_ PVOID Argument2) {
  UNREFERENCED_PARAMETER(Dpc);
  UNREFERENCED_PARAMETER(Argument1);
  UNREFERENCED_PARAMETER(Argument2);
  if (DeferredContext != NULL)
    AdmissionMpoPublishKick((ADMISSION_CONTEXT *)DeferredContext);
}

/* Set3: IRQL up to PROFILE_LEVEL - 1.  At most one request a second and
 * one in flight; above DISPATCH_LEVEL through the DPC (KeInsertQueueDpc is
 * callable at any IRQL), otherwise straight to the work item. */
_Use_decl_annotations_ void AdmissionQueueMpoPublish(
    ADMISSION_CONTEXT *Context) {
  LONG64 now;
  KIRQL irql;
  if (Context == NULL) return;
  if (InterlockedCompareExchangePointer(
          (PVOID volatile *)&Context->MpoPublishWork, NULL, NULL) == NULL ||
      InterlockedCompareExchange(&Context->Mpo.Version, 0, 0) == 0)
    return;
  irql = KeGetCurrentIrql();
  if ((LONG)irql > Context->Mpo.Set3MaxIrql)
    InterlockedExchange(&Context->Mpo.Set3MaxIrql, (LONG)irql);
  now = (LONG64)KeQueryInterruptTime();
  if (now - InterlockedCompareExchange64(&Context->MpoPublishTime100ns, 0, 0) <
          10000000LL ||
      InterlockedCompareExchange(&Context->MpoPublishQueued, 1, 0) != 0)
    return;
  if (irql > DISPATCH_LEVEL) {
    InterlockedIncrement(&Context->Mpo.PublishAboveDispatch);
    (void)KeInsertQueueDpc(&Context->MpoPublishDpc, NULL, NULL);
  } else {
    InterlockedIncrement(&Context->Mpo.PublishAtOrBelowDispatch);
    AdmissionMpoPublishKick(Context);
  }
}

_Use_decl_annotations_ void AdmissionMpoPublishStart(
    ADMISSION_CONTEXT *Context) {
  if (Context == NULL || Context->MpoPublishWork != NULL ||
      Context->PhysicalDeviceObject == NULL)
    return;
  KeInitializeEvent(&Context->MpoPublishIdle, NotificationEvent, TRUE);
  KeInitializeDpc(&Context->MpoPublishDpc, AdmissionMpoPublishDpcRoutine,
                  Context);
  Context->MpoPublishQueued = 0;
  /* Without the item the receipt keeps the DdiPresent-only cadence. */
  Context->MpoPublishWork = IoAllocateWorkItem(Context->PhysicalDeviceObject);
}

_Use_decl_annotations_ void AdmissionMpoPublishStop(
    ADMISSION_CONTEXT *Context) {
  PIO_WORKITEM work;
  if (Context == NULL) return;
  work = (PIO_WORKITEM)InterlockedExchangePointer(
      (PVOID volatile *)&Context->MpoPublishWork, NULL);
  if (work == NULL) return;
  /* A queued DPC sees no item and drops the request; one already running
   * may still queue the old item, which the wait below drains. */
  if (KeRemoveQueueDpc(&Context->MpoPublishDpc))
    InterlockedExchange(&Context->MpoPublishQueued, 0);
  KeFlushQueuedDpcs();
  if (InterlockedCompareExchange(&Context->MpoPublishQueued, 0, 0) != 0)
    (void)KeWaitForSingleObject(&Context->MpoPublishIdle, Executive,
                                KernelMode, FALSE, NULL);
  IoFreeWorkItem(work);
}

_Use_decl_annotations_ void AdmissionRecordDisplayDdi(
    PDEVICE_OBJECT DeviceObject, ULONG DdiId, ULONG Phase, NTSTATUS Status) {
  HANDLE key = NULL;
  LARGE_INTEGER time;
  if (DeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  KeQuerySystemTimePrecise(&time);
  {
    ADMISSION_DISPLAY_DDI_RECEIPT receipt;
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = ADMISSION_DISPLAY_DDI_RECEIPT_VERSION;
    receipt.Bytes = sizeof(receipt);
    receipt.DdiId = DdiId;
    receipt.Phase = Phase;
    receipt.Status = (ULONG)Status;
    receipt.Time = (ULONGLONG)time.QuadPart;
    WriteBinary(key, L"Wom1DisplayDdiReceipt", &receipt, sizeof(receipt));

    /* PnP may delete the device-key values while unwinding a failed adapter
     * start.  Keep the same last observation in the owning service key for
     * post-failure diagnostics; this mirror never feeds a driver decision. */
    {
      OBJECT_ATTRIBUTES attributes;
      UNICODE_STRING servicePath;
      HANDLE serviceKey = NULL;
      RtlInitUnicodeString(
          &servicePath,
          L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\AppleAgxAdmission");
      InitializeObjectAttributes(&attributes, &servicePath,
                                 OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE,
                                 NULL, NULL);
      if (NT_SUCCESS(ZwOpenKey(&serviceKey, KEY_SET_VALUE, &attributes))) {
        WriteBinary(serviceKey, L"Wom1DisplayDdiReceipt", &receipt,
                    sizeof(receipt));
        ZwClose(serviceKey);
      }
    }
  }
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordDwmSourceMap(
    PDEVICE_OBJECT DeviceObject,
    const ADMISSION_DWM_SOURCE_MAP_RECEIPT *Receipt,
    ULONG Ordinal) {
  HANDLE key = NULL;
  WCHAR name[32];
  if (DeviceObject == NULL || Receipt == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1DwmSourceMap", Receipt, sizeof(*Receipt));
  if (Ordinal < 16u &&
      NT_SUCCESS(RtlStringCchPrintfW(name, ARRAYSIZE(name),
                                     L"Wom1DwmSourceMap%02lu", Ordinal)))
    WriteBinary(key, name, Receipt, sizeof(*Receipt));
  if (Receipt->InSelectedRange)
    WriteBinary(key, L"Wom1DwmSourceMapMatch", Receipt, sizeof(*Receipt));
  ZwClose(key);
}

_Use_decl_annotations_ void AdmissionRecordMemoryQualification(
    PDEVICE_OBJECT DeviceObject,
    const ADMISSION_MEMORY_QUALIFICATION *Qualification) {
  HANDLE key = NULL;
  if (DeviceObject == NULL || Qualification == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1MemoryQualification", Qualification,
              sizeof(*Qualification));
  ZwClose(key);
}

_Use_decl_annotations_ VOID AdmissionPagingProfileAdd(volatile LONG64 *Triplet,
                                                      LONGLONG Ticks) {
  LONG64 seen;
  if (Triplet == NULL || Ticks < 0) return;
  InterlockedIncrement64(&Triplet[0]);
  InterlockedAdd64(&Triplet[1], Ticks);
  seen = Triplet[2];
  while (Ticks > seen &&
         InterlockedCompareExchange64(&Triplet[2], Ticks, seen) != seen)
    seen = Triplet[2];
}

/* EXP1052 receipt-only: {version, qpc, frequency}, the paging profile, then
 * the broker client's per-command calls/ticks/max, then (EXP1087) sixteen
 * private scene cache counters.  Never called from the paging path: by DWM's
 * frame-arm escape, and by the GPU worker's receipts when there was paging
 * since.  Written at most every two seconds and never flushed. */
static LONG64 AdmissionPagingProfileCalls(ADMISSION_CONTEXT *Context) {
  LONG64 calls = 0;
  ULONG i;
  for (i = 0u; i < ADMISSION_PAGING_PROFILE_OPS; ++i)
    calls += InterlockedCompareExchange64(&Context->PagingProfile.Build[i][0],
                                          0, 0);
  return calls;
}

_Use_decl_annotations_ BOOLEAN AdmissionPagingProfileChanged(
    ADMISSION_CONTEXT *Context) {
  return Context != NULL && AdmissionPagingProfileCalls(Context) !=
      InterlockedCompareExchange64(&Context->PagingProfile.PublishedCalls, 0, 0);
}

#define ADMISSION_PAGING_PROFILE_WORDS (3u + ADMISSION_PAGING_PROFILE_OPS * 3u + \
    1u + 4u * 3u + 3u * APPLE_AGX_GPUVA_V5_TIMED_COMMANDS + 16u)
static void AdmissionPagingProfileFill(ADMISSION_CONTEXT *Context,
    const APPLE_AGX_GPUVA_V5_CLIENT *Client, const ULONGLONG *PrivateStats,
    LONGLONG now, LARGE_INTEGER frequency,
    ULONGLONG value[ADMISSION_PAGING_PROFILE_WORDS]) {
  ULONG i, at;
  InterlockedExchange64(&Context->PagingProfile.PublishedCalls,
                        AdmissionPagingProfileCalls(Context));
  RtlZeroMemory(value, ADMISSION_PAGING_PROFILE_WORDS * sizeof(*value));
  value[0] = 1u;
  value[1] = (ULONGLONG)now;
  value[2] = (ULONGLONG)frequency.QuadPart;
  at = 3u;
  for (i = 0u; i < ADMISSION_PAGING_PROFILE_OPS; ++i) {
    value[at++] = (ULONGLONG)Context->PagingProfile.Build[i][0];
    value[at++] = (ULONGLONG)Context->PagingProfile.Build[i][1];
    value[at++] = (ULONGLONG)Context->PagingProfile.Build[i][2];
  }
  value[at++] = (ULONGLONG)Context->PagingProfile.UpdatePageTableEntries;
  for (i = 0u; i < 3u; ++i) value[at++] = (ULONGLONG)Context->PagingProfile.QueueToDispatch[i];
  for (i = 0u; i < 3u; ++i) value[at++] = (ULONGLONG)Context->PagingProfile.DispatchToWorker[i];
  for (i = 0u; i < 3u; ++i) value[at++] = (ULONGLONG)Context->PagingProfile.Worker[i];
  for (i = 0u; i < 3u; ++i) value[at++] = (ULONGLONG)Context->PagingProfile.NotifyToDpc[i];
  if (Client != NULL)
    for (i = 0u; i < APPLE_AGX_GPUVA_V5_TIMED_COMMANDS; ++i) {
      value[at + i] = Client->Calls[i];
      value[at + APPLE_AGX_GPUVA_V5_TIMED_COMMANDS + i] = Client->Ticks[i];
      value[at + 2u * APPLE_AGX_GPUVA_V5_TIMED_COMMANDS + i] = Client->MaxTicks[i];
    }
  at += 3u * APPLE_AGX_GPUVA_V5_TIMED_COMMANDS;
  if (PrivateStats != NULL)
    for (i = 0u; i < 16u; ++i) value[at + i] = (ULONGLONG)PrivateStats[i];
}

_Use_decl_annotations_ void AdmissionRecordPagingProfile(
    ADMISSION_CONTEXT *Context, const APPLE_AGX_GPUVA_V5_CLIENT *Client,
    const ULONGLONG *PrivateStats) {
  ULONGLONG value[ADMISSION_PAGING_PROFILE_WORDS];
  LARGE_INTEGER frequency;
  LONGLONG now, last;
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  last = Context->PagingProfile.LastPublishedQpc;
  if (now - last < 2 * frequency.QuadPart ||
      InterlockedCompareExchange64(&Context->PagingProfile.LastPublishedQpc,
                                   now, last) != last)
    return;
  AdmissionQueueDdiStatus(Context);
  AdmissionPagingProfileFill(Context, Client, PrivateStats, now, frequency,
                             value);
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) return;
  WriteBinary(key, L"Wom1G3PagingProfile", value, sizeof(value));
  /* EXP1121 receipt-only census of VidMm's last paging operations. */
  Context->PagingCensus.Version = 1u;
  Context->PagingCensus.Bytes = sizeof(Context->PagingCensus);
  WriteBinary(key, L"Wom1PagingCensus1121", &Context->PagingCensus,
              sizeof(Context->PagingCensus));
  Context->AllocationLife.Version = 1u;
  Context->AllocationLife.Bytes = sizeof(Context->AllocationLife);
  WriteBinary(key, L"Wom1AllocLife1123", &Context->AllocationLife,
              sizeof(Context->AllocationLife));
  Context->DisplayRing.Version = 2u; /* 2: per-kind last flip */
  Context->DisplayRing.Bytes = sizeof(Context->DisplayRing);
  WriteBinary(key, L"Wom1DisplayRing1131", &Context->DisplayRing,
              sizeof(Context->DisplayRing));
  Context->SubmitPath.Version = ADMISSION_SUBMIT_PATH_VERSION;
  Context->SubmitPath.Bytes = sizeof(Context->SubmitPath);
  WriteBinary(key, L"Wom1SubmitPath1135", (const VOID *)&Context->SubmitPath,
              sizeof(Context->SubmitPath));
  ZwClose(key);
}

/* The same value alone, for the GPU worker's export. DWM's write above comes
 * every two seconds while it draws; this one steps in only without it, and
 * leaves DWM's clock alone. */
_Use_decl_annotations_ void AdmissionRecordPagingProfileOnly(
    ADMISSION_CONTEXT *Context, HANDLE Key,
    const APPLE_AGX_GPUVA_V5_CLIENT *Client, const ULONGLONG *PrivateStats) {
  ULONGLONG value[ADMISSION_PAGING_PROFILE_WORDS];
  LARGE_INTEGER frequency;
  LONGLONG now;
  if (Context == NULL || Key == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  now = KeQueryPerformanceCounter(&frequency).QuadPart;
  if (now - InterlockedCompareExchange64(
          &Context->PagingProfile.LastPublishedQpc, 0, 0) <
      3 * frequency.QuadPart) return;
  AdmissionPagingProfileFill(Context, Client, PrivateStats, now, frequency,
                             value);
  WriteBinary(Key, L"Wom1G3PagingProfile", value, sizeof(value));
}

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
_Use_decl_annotations_ void AdmissionRecordM2PoolProbe(
    ADMISSION_CONTEXT *Context, const ADMISSION_POOL_PROBE *Probe) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      Probe == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1M2PoolProbe", Probe, sizeof(*Probe));
  (void)ZwFlushKey(key);
  ZwClose(key);
}
#endif

/* G4-r3 (EXP1296): Wom1GpuReset, flushed: a failed adapter reset bugchecks
 * right after it (VIDEO_TDR_FAILURE). */
_Use_decl_annotations_ void AdmissionRecordGpuReset(ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(
          Context->PhysicalDeviceObject, PLUGPLAY_REGKEY_DEVICE,
          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1GpuReset", &Context->GpuReset,
              sizeof(Context->GpuReset));
  /* EXP1899N: the refused preemption that led to the reset, when one did */
  if (InterlockedCompareExchange(&Context->PreemptRefusalClaim, 0, 0) == 2)
    WriteBinary(key, L"Wom1PreemptRefusal", &Context->PreemptRefusal,
                sizeof(Context->PreemptRefusal));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
void AdmissionQueueDdiStatus(ADMISSION_CONTEXT *Context) {
  UNREFERENCED_PARAMETER(Context);
}
#endif

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
/* Sole publisher: the serial PASSIVE worker. Heap snapshot avoids adding 6 KiB to the KMD stack.
 * First records are immutable after release publication; counters are sampled
 * atomically, independently (not a globally atomic point-in-time snapshot). */
static void AdmissionWriteDdiStatuses(ADMISSION_CONTEXT *Context) {
  struct SNAPSHOT {
    ULONG Version, Bytes, Slots, SlotBytes;
    ULONGLONG Qpc, Frequency;
    ADMISSION_DDI_STATUS_SLOT Entries[ADMISSION_DDI_STATUS_SLOTS];
  } *snapshot;
  LARGE_INTEGER frequency;
  HANDLE key = NULL;
  ULONG i;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  snapshot = ExAllocatePool2(POOL_FLAG_PAGED, sizeof(*snapshot), ADMISSION_POOL_TAG);
  if (snapshot == NULL) return;
  snapshot->Version = 1u;
  snapshot->Bytes = sizeof(*snapshot);
  snapshot->Slots = ADMISSION_DDI_STATUS_SLOTS;
  snapshot->SlotBytes = sizeof(ADMISSION_DDI_STATUS_SLOT);
  snapshot->Qpc = KeQueryPerformanceCounter(&frequency).QuadPart;
  snapshot->Frequency = frequency.QuadPart;
  for (i = 0u; i < ADMISSION_DDI_STATUS_SLOTS; ++i) {
    ADMISSION_DDI_STATUS_SLOT *source = &AdmissionDdiStatuses[i];
    ADMISSION_DDI_STATUS_SLOT *target = &snapshot->Entries[i];
    if (InterlockedCompareExchange(&source->Ready, 2, 2) == 2) {
      target->Qpc = source->Qpc;
      target->Allocation = source->Allocation;
      target->Object = source->Object;
      target->Operation = source->Operation;
      target->Status = source->Status;
      target->Ready = 2;
    }
    target->Count = InterlockedCompareExchange64(&source->Count, 0, 0);
  }
  if (NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
      PLUGPLAY_REGKEY_DEVICE, KEY_SET_VALUE, &key))) {
    WriteBinary(key, L"Wom1DdiStatus", snapshot, sizeof(*snapshot));
    ZwClose(key);
  }
  ExFreePoolWithTag(snapshot, ADMISSION_POOL_TAG);
}

#endif

/* PD-1c (KMD-D2): Wom1StopReceipt, a ring of the last 4 stop-path calls
 * (Caller 2 StopDevice / 26 release / 3 Remove / 0xF failed start), flushed on
 * each call. PASSIVE_LEVEL. RQ-1: v2, Event.Detail names a refused check
 * and the quiesce outcome. */
#define ADMISSION_STOP_RING 4u
typedef struct _ADMISSION_STOP_RING_ENTRY {
  ULONG Sequence, Reserved;
  LONGLONG Qpc;
  ADMISSION_STOP_EVENT Event;
} ADMISSION_STOP_RING_ENTRY;
typedef struct _ADMISSION_STOP_RECEIPT {
  ULONG Version, Bytes, Count, Next;
  ADMISSION_STOP_RING_ENTRY Entry[ADMISSION_STOP_RING];
} ADMISSION_STOP_RECEIPT;
C_ASSERT(sizeof(APPLE_AGX_RELEASE_INFO) == 32);
C_ASSERT(sizeof(ADMISSION_STOP_EVENT) == 80);
C_ASSERT(sizeof(ADMISSION_STOP_RING_ENTRY) == 96);
C_ASSERT(sizeof(ADMISSION_STOP_RECEIPT) == 16 + 4 * 96);

/* RQ-1 readout (3085): the devnode's Device Parameters are deleted with the
 * devnode (w2-agxremove: DEVNODE_REMAINS False), and with them the stop
 * ring. The ring is mirrored into the service key, which survives. */
static WCHAR AdmissionServicePathBuffer[256];
static UNICODE_STRING AdmissionServicePath;

_Use_decl_annotations_ VOID AdmissionRememberServicePath(
    PUNICODE_STRING RegistryPath) {
  if (RegistryPath == NULL || RegistryPath->Buffer == NULL ||
      RegistryPath->Length == 0u ||
      RegistryPath->Length >= sizeof(AdmissionServicePathBuffer))
    return;
  RtlCopyMemory(AdmissionServicePathBuffer, RegistryPath->Buffer,
                RegistryPath->Length);
  AdmissionServicePath.Buffer = AdmissionServicePathBuffer;
  AdmissionServicePath.Length = RegistryPath->Length;
  AdmissionServicePath.MaximumLength = (USHORT)sizeof(AdmissionServicePathBuffer);
}

static HANDLE AdmissionOpenServiceKey(ACCESS_MASK Access) {
  OBJECT_ATTRIBUTES attributes;
  HANDLE key = NULL;
  if (AdmissionServicePath.Buffer == NULL) return NULL;
  InitializeObjectAttributes(&attributes, &AdmissionServicePath,
                             OBJ_CASE_INSENSITIVE | OBJ_KERNEL_HANDLE, NULL, NULL);
  return NT_SUCCESS(ZwOpenKey(&key, Access, &attributes)) ? key : NULL;
}

_Use_decl_annotations_ VOID AdmissionRecordStopReceipt(
    PDEVICE_OBJECT DeviceObject, const ADMISSION_STOP_EVENT *Event) {
  HANDLE key = NULL, service = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u, slot;
  ADMISSION_STOP_RECEIPT receipt;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ADMISSION_STOP_RECEIPT)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value = (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  if (Event == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
  if (DeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_QUERY_VALUE | KEY_SET_VALUE, &key)))
    key = NULL;
  service = AdmissionOpenServiceKey(KEY_QUERY_VALUE | KEY_SET_VALUE);
  if (key == NULL && service == NULL) return;
  RtlInitUnicodeString(&name, L"Wom1StopReceipt");
  RtlZeroMemory(&receipt, sizeof(receipt));
  /* The device ring is authoritative; without the device key, the mirror. */
  if (NT_SUCCESS(ZwQueryValueKey(key != NULL ? key : service, &name,
                                 KeyValuePartialInformation, value,
                                 sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_BINARY && value->DataLength == sizeof(receipt))
    RtlCopyMemory(&receipt, value->Data, sizeof(receipt));
  if (receipt.Version != 2u || receipt.Bytes != sizeof(receipt) ||
      receipt.Next >= ADMISSION_STOP_RING) {
    RtlZeroMemory(&receipt, sizeof(receipt));
    receipt.Version = 2u; /* RQ-1: v2 adds Event.Detail */
    receipt.Bytes = (ULONG)sizeof(receipt);
  }
  slot = receipt.Next;
  ++receipt.Count;
  receipt.Entry[slot].Sequence = receipt.Count;
  receipt.Entry[slot].Reserved = 0u;
  receipt.Entry[slot].Qpc = KeQueryPerformanceCounter(NULL).QuadPart;
  receipt.Entry[slot].Event = *Event;
  receipt.Next = (slot + 1u) % ADMISSION_STOP_RING;
  if (key != NULL) {
    (void)ZwSetValueKey(key, &name, 0, REG_BINARY, &receipt, (ULONG)sizeof(receipt));
    (void)ZwFlushKey(key);
    ZwClose(key);
  }
  if (service != NULL) {
    (void)ZwSetValueKey(service, &name, 0, REG_BINARY, &receipt, (ULONG)sizeof(receipt));
    (void)ZwFlushKey(service);
    ZwClose(service);
  }
}

_Use_decl_annotations_ VOID AdmissionRecordDisplayPower(
    ADMISSION_CONTEXT *Context) {
  ADMISSION_DISPLAY_POWER_RECEIPT snapshot;
  HANDLE key = NULL;

  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return;
  RtlCopyMemory(&snapshot, (const VOID *)&Context->DisplayPower.Receipt,
                sizeof(snapshot));
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
                                          PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  WriteBinary(key, L"Wom1DisplayPowerReceipt", &snapshot, sizeof(snapshot));
  ZwClose(key);
}
