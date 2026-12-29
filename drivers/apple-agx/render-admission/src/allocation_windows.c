#include "render_admission.h"
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#include "render_allocation_probe.h"
#endif

#define ADMISSION_LOCAL_SEGMENT_SET \
  (1u << (ADMISSION_MEMORY_LOCAL_SEGMENT - 1u))
#define ADMISSION_APERTURE_SEGMENT_SET \
  (1u << (ADMISSION_MEMORY_APERTURE_SEGMENT - 1u))
#define ADMISSION_CPU_VISIBLE_SEGMENT_SET \
  (ADMISSION_APERTURE_SEGMENT_SET | ADMISSION_LOCAL_SEGMENT_SET)
#define ADMISSION_POOL_SEGMENT_SET \
  (1u << (ADMISSION_MEMORY_POOL_SEGMENT - 1u))

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
static VOID AdmissionR105Apply(DXGK_ALLOCATIONINFO *Info,
                               const ADMISSION_R105_OVERRIDE *Override) {
  if (Override->CloneClass0) {
    Info->Alignment = (UINT)ADMISSION_ALLOCATION_ALIGNMENT;
    Info->SupportedReadSegmentSet = ADMISSION_CPU_VISIBLE_SEGMENT_SET;
    Info->SupportedWriteSegmentSet = ADMISSION_CPU_VISIBLE_SEGMENT_SET;
    Info->FlagsWddm2.AccessedPhysically = 1u;
    return;
  }
  switch (Override->ReadMode) {
  case 0u: Info->SupportedReadSegmentSet = ADMISSION_LOCAL_SEGMENT_SET; break;
  case 1u: Info->SupportedReadSegmentSet = ADMISSION_CPU_VISIBLE_SEGMENT_SET; break;
  default: Info->MmuSet = 1u; break;
  }
  Info->FlagsWddm2.AccessedPhysically = Override->AccessedPhysically;
  if (Override->PageMode == 0u)
    Info->Alignment = (UINT)ADMISSION_ALLOCATION_ALIGNMENT;
  else {
    Info->MinimumPageSize = Override->PageMode == 1u
                                ? DXGK_PAGESIZE_16KB : DXGK_PAGESIZE_4KB;
    Info->RecommendedPageSize = Info->MinimumPageSize;
  }
}

static VOID AdmissionR105RecordEcho(PDEVICE_OBJECT DeviceObject,
                                    const ADMISSION_R105_OVERRIDE *Override,
                                    APPLE_AGX_U32 ClassId,
                                    APPLE_AGX_U32 RequestBits,
                                    const DXGK_ALLOCATIONINFO *Info) {
  ADMISSION_R105_ECHO echo = {0};
  UNICODE_STRING name;
  HANDLE key;
  if (DeviceObject == NULL || Info == NULL || Override == NULL)
    return;
  echo.Version = 1u;
  echo.Bytes = sizeof(echo);
  echo.Token = Override->Token;
  echo.ClassId = ClassId;
  echo.RequestBits = RequestBits;
  echo.AlignmentOrPages = Info->Alignment;
  echo.Size = (APPLE_AGX_U64)Info->Size;
  echo.PitchAlignedSize = (APPLE_AGX_U64)Info->PitchAlignedSize;
  echo.PreferredSegment = Info->PreferredSegment.Value;
  echo.HintedBank = Info->HintedBank.Value;
  echo.ReadOrMmuSet = Info->SupportedReadSegmentSet;
  echo.WriteSegmentSet = Info->SupportedWriteSegmentSet;
  echo.EvictionSegmentSet = Info->EvictionSegmentSet;
  echo.FlagsWddm2 = Info->FlagsWddm2.Value;
  echo.AllocationPriority = Info->AllocationPriority;
  echo.Flags2 = Info->Flags2.Value;
  echo.PhysicalAdapterIndex = Info->PhysicalAdapterIndex;
  echo.OutputPresent = Info->hAllocation != NULL;
  if (!NT_SUCCESS(IoOpenDeviceRegistryKey(DeviceObject, PLUGPLAY_REGKEY_DEVICE,
                                          KEY_SET_VALUE, &key)))
    return;
  RtlInitUnicodeString(&name, L"Wom1R105Echo");
  (void)ZwSetValueKey(key, &name, 0u, REG_BINARY, &echo, sizeof(echo));
  (void)ZwFlushKey(key);
  ZwClose(key);
}

/* M2-f7 (EXP1265-C): the largest General-class BO. Every Mesa BO is
 * CPU-visible, and while the segment-3 pool is mapped it lives there, so the
 * segment's size bounds it. Without the pool the legacy 16 MiB arena bound
 * stays. */
_Use_decl_annotations_ ULONGLONG AdmissionGeneralMaximumBytes(
    const ADMISSION_CONTEXT *Context) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_SCANOUT_MEMORY_VIEW pool;
  if (Context != NULL && AdmissionMemoryPoolView(Context, &pool) &&
      Context->PoolBytes > ADMISSION_WIN32_ALLOCATION_LEGACY_MAX_BYTES)
    return Context->PoolBytes &
           ~(ULONGLONG)(ADMISSION_ALLOCATION_ALIGNMENT - 1u);
#endif
  UNREFERENCED_PARAMETER(Context);
  return ADMISSION_WIN32_ALLOCATION_LEGACY_MAX_BYTES;
}

/* Create and Open both receive the same 72-byte R105 request. Normalize it
 * identically in both DDIs so the stored and reopened descriptions match. */
static BOOLEAN AdmissionR105ParsePrivate(
    const VOID *PrivateData, UINT PrivateBytes,
    ADMISSION_R105_OVERRIDE *Override,
    ADMISSION_ALLOCATION_DESCRIPTION *Description,
    APPLE_AGX_U32 *ClassId, APPLE_AGX_U32 *Flags,
    ADMISSION_WIN32_TRANSPORT_RESULT *ParseResult,
    ULONGLONG MaximumGeneralBytes) {
  ADMISSION_WIN32_ALLOCATION_CREATE normalized;
  if (!AdmissionR105Decode(PrivateData, PrivateBytes, TRUE, Override))
    return FALSE;
  normalized = *(const ADMISSION_WIN32_ALLOCATION_CREATE *)PrivateData;
  normalized.Reserved[0] = 0u;
  normalized.Reserved[1] = 0u;
  if (normalized.ClassId == 0u)
    *ParseResult = AdmissionWin32AllocationCreateValidateEx(
        &normalized.Allocation, sizeof(normalized.Allocation),
        Description, ClassId, Flags, MaximumGeneralBytes);
  else
    *ParseResult = AdmissionWin32AllocationCreateValidateEx(
        &normalized, sizeof(normalized), Description, ClassId, Flags,
        MaximumGeneralBytes);
  return TRUE;
}
#endif

C_ASSERT(D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ==
         ADMISSION_WIN32_ALLOCATION_STAGING_CPUVISIBLE);
C_ASSERT(D3DDDIFMT_A8 == ADMISSION_WIN32_ALLOCATION_FORMAT_A8);
C_ASSERT(D3DDDIFMT_A8R8G8B8 == ADMISSION_ALLOCATION_FORMAT_A8R8G8B8);
C_ASSERT(D3DDDIFMT_X8R8G8B8 == ADMISSION_ALLOCATION_FORMAT_X8R8G8B8);
C_ASSERT(D3DDDIFMT_A8B8G8R8 == ADMISSION_ALLOCATION_FORMAT_A8B8G8R8);
C_ASSERT(D3DDDIFMT_X8B8G8R8 == ADMISSION_ALLOCATION_FORMAT_X8B8G8R8);
/* The staging Type is private: no GDI surface type may ever equal it. */
C_ASSERT(D3DKMDT_GDISURFACE_EXISTINGSYSMEM <
         ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING);
/* PITCH-1: the allocator's display class names the WDK GDI texture type. */
C_ASSERT(D3DKMDT_GDISURFACE_TEXTURE ==
         ADMISSION_ALLOCATION_TYPE_GDI_TEXTURE);
C_ASSERT(D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ==
         ADMISSION_ALLOCATION_TYPE_GDI_STAGING_CPUVISIBLE);
C_ASSERT(D3DKMDT_GDISURFACE_LOOKUPTABLE ==
         ADMISSION_ALLOCATION_TYPE_GDI_LOOKUPTABLE);
C_ASSERT(D3DDDIFMT_A8 == ADMISSION_ALLOCATION_FORMAT_A8);

#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
static VOID AdmissionOpenAllocationTraceWrite(
    ADMISSION_CONTEXT *Context, ULONG Field, ULONG Value) {
  volatile ULONG64 *request;
  volatile ULONG *command;
  if (Context == NULL || Context->BrokerBase == NULL)
    return;
  request = (volatile ULONG64 *)(Context->BrokerBase +
      J313_AGX_G2_POWER_REG_REQUEST_SEQUENCE);
  command = (volatile ULONG *)(Context->BrokerBase +
      J313_AGX_G2_POWER_REG_COMMAND);
  WRITE_REGISTER_ULONG64(
      request, AdmissionOpenAllocationTraceWord(Field, Value));
  WRITE_REGISTER_ULONG(command, J313_AGX_G2_POWER_CMD_QUERY);
}

static BOOLEAN AdmissionOpenAllocationTraceBegin(
    ADMISSION_CONTEXT *Context, const ADMISSION_DEVICE *Device,
    const DXGKARG_OPENALLOCATION *Args) {
  const DXGK_OPENALLOCATIONINFO *info = NULL;
  if (Context == NULL || Device == NULL || Context->BrokerBase == NULL ||
      InterlockedCompareExchange(
          &Context->OpenAllocationTraceClaimed, 1, 0) != 0)
    return FALSE;
  if (Args != NULL && Args->NumAllocations != 0u &&
      Args->pOpenAllocation != NULL)
    info = &Args->pOpenAllocation[0];
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceVersion, 1u);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceIrql,
      (ULONG)KeGetCurrentIrql());
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceDeviceFlags,
      Device->Object.Flags);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceCount,
      Args == NULL ? 0u : Args->NumAllocations);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceFlags,
      Args == NULL ? 0u : Args->Flags.Value);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceSubresource,
      Args == NULL ? 0u : Args->SubresourceIndex);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceHandle,
      info == NULL ? 0u : info->hAllocation);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTracePrivateSize,
      info == NULL ? 0u : info->PrivateDriverDataSize);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceDeviceSpecificPresent,
      info != NULL && info->hDeviceSpecificAllocation != NULL ? 1u : 0u);
  return TRUE;
}

static VOID AdmissionOpenAllocationTraceResult(
    ADMISSION_CONTEXT *Context, BOOLEAN Enabled, ULONG Guard,
    NTSTATUS Status) {
  if (!Enabled || Context == NULL)
    return;
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceGuard, Guard);
  AdmissionOpenAllocationTraceWrite(
      Context, AdmissionOpenAllocationTraceStatus, (ULONG)Status);
}
#else
#define AdmissionOpenAllocationTraceBegin(Context, Device, Args)             \
  ((void)(Context), (void)(Device), (void)(Args), FALSE)
#define AdmissionOpenAllocationTraceResult(Context, Enabled, Guard, Status)  \
  do {                                                                       \
    (void)(Context);                                                         \
    (void)(Enabled);                                                         \
    (void)(Guard);                                                           \
    (void)(Status);                                                          \
  } while (0)
#endif

static BOOLEAN AdmissionFormatBytesPerPixel(D3DDDIFORMAT Format,
                                             PULONG BytesPerPixel) {
  if (BytesPerPixel == NULL)
    return FALSE;
  switch (Format) {
  case D3DDDIFMT_A8B8G8R8:
  case D3DDDIFMT_X8B8G8R8:
  case D3DDDIFMT_A8R8G8B8:
  case D3DDDIFMT_X8R8G8B8:
    *BytesPerPixel = 4u;
    return TRUE;
  case D3DDDIFMT_A8:
    *BytesPerPixel = 1u;
    return TRUE;
  default:
    *BytesPerPixel = 0u;
    return FALSE;
  }
}

static BOOLEAN AdmissionSurfaceTypeSupported(D3DKMDT_GDISURFACETYPE Type,
                                              D3DDDIFORMAT Format,
                                              PBOOLEAN CpuVisible) {
  if (CpuVisible == NULL)
    return FALSE;
  *CpuVisible = FALSE;
  switch (Type) {
  case D3DKMDT_GDISURFACE_TEXTURE:
  case D3DKMDT_GDISURFACE_STAGING:
    break;
  case D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE:
  case D3DKMDT_GDISURFACE_EXISTINGSYSMEM:
    *CpuVisible = TRUE;
    break;
  case D3DKMDT_GDISURFACE_LOOKUPTABLE:
    return Format == D3DDDIFMT_A8;
  default:
    return FALSE;
  }
  if (Format == D3DDDIFMT_A8)
    return Type == D3DKMDT_GDISURFACE_STAGING ||
           Type == D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE;
  return TRUE;
}

static NTSTATUS AdmissionGetStandardAllocationDriverDataImpl(
    HANDLE Adapter,
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *StandardAllocation) {
  D3DKMDT_GDISURFACEDATA *surface = NULL;
  D3DKMDT_SHADOWSURFACEDATA *shadow = NULL;
  D3DKMDT_STAGINGSURFACEDATA *staging = NULL;
  ADMISSION_ALLOCATION_DESCRIPTION description;
  ADMISSION_PRESENT_RESOURCE_DATA resource = {0};
  ULONG bytesPerPixel;
  UINT suppliedBytes, suppliedResource;
  BOOLEAN cpuVisible;
  /* Wom1GdiAccel: a GDI surface carries resource data. CreateAllocation tells
   * it by that from the shared primary, and D3D11 and D3D12 open it as the
   * texture its DXGI_FORMAT names. */
  const BOOLEAN gdi = Adapter != NULL && StandardAllocation != NULL &&
      ((const ADMISSION_CONTEXT *)Adapter)->GdiAccel &&
      StandardAllocation->StandardAllocationType ==
          D3DKMDT_STANDARDALLOCATION_GDISURFACE;

  if (Adapter == NULL || StandardAllocation == NULL ||
      (StandardAllocation->StandardAllocationType !=
           D3DKMDT_STANDARDALLOCATION_GDISURFACE &&
       StandardAllocation->StandardAllocationType !=
           D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE &&
       StandardAllocation->StandardAllocationType !=
           D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE &&
       (StandardAllocation->StandardAllocationType !=
            D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE ||
        ((const ADMISSION_CONTEXT *)Adapter)->PresentStagingOff)) ||
      StandardAllocation->PhysicalAdapterIndex != 0u ||
      (StandardAllocation->pResourcePrivateDriverData != NULL && !gdi))
    return STATUS_INVALID_PARAMETER;
  /* EXISTINGSYSMEM is memory of the caller, pinned page by page: scattered
   * 4 KiB pages fill no 16 KiB page of this GPU, so it could never be the
   * source of a GPU blt. An allocation nothing can read would come out as a
   * hole in the window; without one GDI has to use its own surface. */
  if (gdi && StandardAllocation->pCreateGdiSurfaceData != NULL &&
      StandardAllocation->pCreateGdiSurfaceData->Type ==
          D3DKMDT_GDISURFACE_EXISTINGSYSMEM)
    return STATUS_NO_MEMORY;
  suppliedBytes = StandardAllocation->AllocationPrivateDriverDataSize;
  suppliedResource = StandardAllocation->ResourcePrivateDriverDataSize;
  StandardAllocation->AllocationPrivateDriverDataSize = sizeof(description);
  StandardAllocation->ResourcePrivateDriverDataSize =
      gdi ? (UINT)sizeof(resource) : 0u;
  /* The sizing phase must not modify the standard creation-data union. */
  if (StandardAllocation->pAllocationPrivateDriverData == NULL)
    return STATUS_SUCCESS;
  if (suppliedBytes < sizeof(description) ||
      (gdi && (StandardAllocation->pResourcePrivateDriverData == NULL ||
               suppliedResource < sizeof(resource))))
    return STATUS_BUFFER_TOO_SMALL;

  if (StandardAllocation->StandardAllocationType ==
      D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE) {
    const D3DKMDT_SHAREDPRIMARYSURFACEDATA *primary =
        StandardAllocation->pCreateSharedPrimarySurfaceData;
    /* Windows tags/pins the primary. Its backing uses our existing linear
       local-segment allocation, not a new resource or platform owner. */
    /* rc106: any offered source mode (2560x1600 alone unless the broker
     * scales); its linear pitch is the mode stride. */
    if (primary == NULL || primary->VidPnSourceId != 0u ||
        !AdmissionScanoutFormatSupported((ADMISSION_CONTEXT *)Adapter,
                                         primary->Format) ||
        !AdmissionAllocationDescribe(
            primary->Width, primary->Height, 4u,
            (UINT)D3DKMDT_GDISURFACE_TEXTURE, (UINT)primary->Format,
            0u, &description) ||
        !AdmissionScanoutSourceModeSupported(
            (ADMISSION_CONTEXT *)Adapter, primary->Width, primary->Height,
            description.Pitch))
      return STATUS_INVALID_PARAMETER;
  } else if (StandardAllocation->StandardAllocationType ==
             D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE) {
    shadow = StandardAllocation->pCreateShadowSurfaceData;
    if (shadow == NULL ||
        !AdmissionScanoutFormatSupported((ADMISSION_CONTEXT *)Adapter,
                                         shadow->Format) ||
        !AdmissionAllocationDescribe(
            shadow->Width, shadow->Height, 4u,
            (UINT)D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE,
            (UINT)shadow->Format, 1u, &description))
      return STATUS_INVALID_PARAMETER;
  } else if (StandardAllocation->StandardAllocationType ==
             D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE) {
    /* A redirected (blt-model) present: dxgkrnl blts the back buffer into
     * this surface through DxgkDdiPresent, locks it and lets win32k draw it
     * into the window with the Pitch returned here. Refusing it makes every
     * such present PRESENT_OCCLUDED: the application runs, nothing is shown.
     * The creation data has no format; win32k reads a 32-bpp BGRX bitmap. */
    staging = StandardAllocation->pCreateStagingSurfaceData;
    if (staging == NULL ||
        !AdmissionAllocationDescribe(
            staging->Width, staging->Height, 4u,
            ADMISSION_ALLOCATION_TYPE_PRESENT_STAGING,
            (UINT)D3DDDIFMT_X8R8G8B8, 1u, &description))
      return STATUS_INVALID_PARAMETER;
  } else {
    surface = StandardAllocation->pCreateGdiSurfaceData;
    if (surface == NULL || surface->Flags.Value != 0u ||
        !AdmissionFormatBytesPerPixel(surface->Format, &bytesPerPixel) ||
        !AdmissionSurfaceTypeSupported(surface->Type, surface->Format,
                                       &cpuVisible) ||
        !AdmissionAllocationDescribe(
            surface->Width, surface->Height, bytesPerPixel,
            (UINT)surface->Type, (UINT)surface->Format,
            cpuVisible ? 1u : 0u, &description) ||
        (gdi && !AdmissionGdiSurfaceResource(&description, &resource)))
      return STATUS_INVALID_PARAMETER;
  }
  if (gdi)
    RtlCopyMemory(StandardAllocation->pResourcePrivateDriverData, &resource,
                  sizeof(resource));
  if (surface != NULL)
    surface->Pitch = description.Pitch;
  if (shadow != NULL)
    shadow->Pitch = description.Pitch;
  if (staging != NULL)
    staging->Pitch = description.Pitch;
  RtlCopyMemory(StandardAllocation->pAllocationPrivateDriverData,
                &description, sizeof(description));
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiGetStandardAllocationDriverData(
    HANDLE Adapter,
    DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *StandardAllocation) {
  NTSTATUS status = AdmissionGetStandardAllocationDriverDataImpl(
      Adapter, StandardAllocation);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  AdmissionRecordG1bDdiFailure(
      context == NULL ? NULL : context->PhysicalDeviceObject, 1u, status);
#endif
  if (Adapter != NULL && StandardAllocation != NULL &&
      ((const ADMISSION_CONTEXT *)Adapter)->GdiAccel &&
      StandardAllocation->StandardAllocationType ==
          D3DKMDT_STANDARDALLOCATION_GDISURFACE &&
      StandardAllocation->pCreateGdiSurfaceData != NULL &&
      (!NT_SUCCESS(status) ||
       StandardAllocation->pAllocationPrivateDriverData != NULL)) {
    const D3DKMDT_GDISURFACEDATA *data =
        StandardAllocation->pCreateGdiSurfaceData;
    ULONG surface[6] = {(ULONG)data->Type, (ULONG)data->Format, data->Width,
                        data->Height, (ULONG)status, data->Flags.Value};
    AdmissionNoteGdiSurface((ADMISSION_CONTEXT *)Adapter,
        NT_SUCCESS(status) ? AdmissionGdiDescribed : AdmissionGdiRefused,
        (ULONG)data->Type, 0u, 0ULL, status, surface, RTL_NUMBER_OF(surface));
  }
  if (Adapter != NULL && StandardAllocation != NULL &&
      (!NT_SUCCESS(status) ||
       StandardAllocation->StandardAllocationType ==
           D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE)) {
    ULONG detail[3] = {(ULONG)StandardAllocation->StandardAllocationType};
    ULONG reason = ADMISSION_PRESENT_STAGING_DESCRIBE_DATA;
    if (StandardAllocation->StandardAllocationType ==
        D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE) {
      if (StandardAllocation->pCreateStagingSurfaceData != NULL) {
        detail[1] = StandardAllocation->pCreateStagingSurfaceData->Width;
        detail[2] = StandardAllocation->pCreateStagingSurfaceData->Height;
      }
      if (((const ADMISSION_CONTEXT *)Adapter)->PresentStagingOff)
        reason = ADMISSION_PRESENT_STAGING_DESCRIBE_OFF;
    } else if (StandardAllocation->StandardAllocationType !=
                   D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE &&
               StandardAllocation->StandardAllocationType !=
                   D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE &&
               StandardAllocation->StandardAllocationType !=
                   D3DKMDT_STANDARDALLOCATION_GDISURFACE) {
      reason = ADMISSION_PRESENT_STAGING_DESCRIBE_TYPE;
    }
    AdmissionNotePresentStaging((ADMISSION_CONTEXT *)Adapter,
        NT_SUCCESS(status) ? AdmissionPresentStagingDescribed
                           : AdmissionPresentStagingDescribeRefused,
        reason, status, detail, RTL_NUMBER_OF(detail));
  }
  return status;
}

/* EXP1123 receipt-only: memory ring, published with the paging profile. */
static ADMISSION_ALLOCATION_LIFE_ENTRY *AdmissionAllocationLifeSlot(
    ADMISSION_CONTEXT *Context, ULONG Kind, PVOID Allocation) {
  ADMISSION_ALLOCATION_LIFE_ENTRY *e;
  ULONG slot = (ULONG)InterlockedIncrement(&Context->AllocationLife.Next) - 1u;
  e = &Context->AllocationLife.Entries[slot % ADMISSION_ALLOCATION_LIFE_ENTRIES];
  RtlZeroMemory(e, sizeof(*e));
  e->Qpc = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
  e->Allocation = (ULONGLONG)(ULONG_PTR)Allocation;
  e->Kind = Kind;
  e->ProcessId = HandleToULong(PsGetCurrentProcessId());
  return e;
}

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
/* MP-2 (measurement only): device value Wom1LocalPlacementMinMiB, read at
 * each GPU-only allocation of >= 16 MiB so a probe script can change it
 * between arms of one boot. A GPU-only class allocation of at least that
 * many MiB skips the pool segment and takes the local segment (2, the
 * physically contiguous firmware reserve). Absent or 0: unchanged. */
static ULONGLONG AdmissionLocalPlacementMinBytes(ADMISSION_CONTEXT *Context) {
  HANDLE key = NULL;
  UNICODE_STRING name;
  ULONG bytes = 0u;
  ULONGLONG minimum = 0ULL;
  union {
    ULONGLONG Alignment;
    UCHAR Buffer[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
  } data;
  PKEY_VALUE_PARTIAL_INFORMATION value =
      (PKEY_VALUE_PARTIAL_INFORMATION)data.Buffer;
  if (Context == NULL || Context->PhysicalDeviceObject == NULL ||
      !NT_SUCCESS(IoOpenDeviceRegistryKey(Context->PhysicalDeviceObject,
          PLUGPLAY_REGKEY_DEVICE, KEY_QUERY_VALUE, &key)))
    return 0ULL;
  RtlInitUnicodeString(&name, L"Wom1LocalPlacementMinMiB");
  if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation,
                                 value, sizeof(data.Buffer), &bytes)) &&
      value->Type == REG_DWORD && value->DataLength == sizeof(ULONG))
    minimum = (ULONGLONG)*(const ULONG *)value->Data << 20;
  ZwClose(key);
  return minimum;
}
#endif

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
/* D1: records what the creating process holds in segment 2; FALSE only when
 * its scan-out primaries alone exceed the segment (render_local_charge.h).
 * DxgkDdiCreateAllocation runs in the context of the creating process. */
static BOOLEAN AdmissionLocalChargeBegin(ADMISSION_CONTEXT *Context,
    ADMISSION_ALLOCATION_HANDLE *Allocation, ULONGLONG Bytes) {
  const ULONGLONG limit = Context->LocalChargeOff ? 0ULL :
      AdmissionMemoryVidMmLocalBytes(&Context->Memory);
  const ULONGLONG process = (ULONGLONG)(ULONG_PTR)PsGetCurrentProcessId();
  KIRQL irql;
  UINT slot;
  KeAcquireSpinLock(&Context->LocalChargeLock, &irql);
  slot = AdmissionLocalChargeAdd(&Context->LocalCharge, process, Bytes,
                                 Allocation->WrittenPrimary != 0u, limit);
  KeReleaseSpinLock(&Context->LocalChargeLock, irql);
  AdmissionRecordLocalCharge(Context, slot == ADMISSION_LOCAL_CHARGE_REFUSED);
  if (slot == ADMISSION_LOCAL_CHARGE_REFUSED) return FALSE;
  if (slot != ADMISSION_LOCAL_CHARGE_UNCOUNTED) {
    Allocation->LocalChargeSlot = slot;
    Allocation->LocalChargeBytes = Bytes;
  }
  return TRUE;
}

static VOID AdmissionLocalChargeEnd(ADMISSION_CONTEXT *Context,
                                    ADMISSION_ALLOCATION_HANDLE *Allocation) {
  KIRQL irql;
  if (Allocation->LocalChargeSlot == 0u) return;
  KeAcquireSpinLock(&Context->LocalChargeLock, &irql);
  AdmissionLocalChargeRelease(&Context->LocalCharge,
      Allocation->LocalChargeSlot, Allocation->LocalChargeBytes,
      Allocation->WrittenPrimary != 0u);
  KeReleaseSpinLock(&Context->LocalChargeLock, irql);
  Allocation->LocalChargeSlot = 0u;
  AdmissionRecordLocalCharge(Context, FALSE); /* the totals after a burst */
}

static VOID AdmissionLocalChargeTarget(ADMISSION_CONTEXT *Context,
                                       ULONGLONG Bytes, BOOLEAN Placed) {
  KIRQL irql;
  KeAcquireSpinLock(&Context->LocalChargeLock, &irql);
  AdmissionLocalChargePool(&Context->LocalCharge, Bytes, Placed);
  KeReleaseSpinLock(&Context->LocalChargeLock, irql);
  AdmissionRecordLocalCharge(Context, !Placed);
}
#endif

static NTSTATUS AdmissionCreateAllocationImpl(
    HANDLE Adapter, DXGKARG_CREATEALLOCATION *Args) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  const ADMISSION_PRESENT_RESOURCE_DATA *resourceData = NULL;
  DXGK_ALLOCATIONINFO *info;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  ADMISSION_ALLOCATION_DESCRIPTION parsedDescription;
  ADMISSION_WIN32_TRANSPORT_RESULT parseResult;
  ADMISSION_ALLOCATION_HANDLE *allocation;
  ULONGLONG aligned;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  BOOLEAN localPlacement = FALSE; /* MP-2 measurement switch */
  BOOLEAN presentStaging = FALSE; /* a redirected present's staging surface */
  BOOLEAN poolTarget = FALSE; /* a render target that is no back buffer */
  BOOLEAN gdiSurface = FALSE; /* Wom1GdiAccel: described by this driver */
#endif
  APPLE_AGX_U32 classId = 0u;
  APPLE_AGX_U32 flags = 0u;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_R105_OVERRIDE r105 = {0};
  BOOLEAN r105Enabled = FALSE;
  ADMISSION_SCANOUT_MEMORY_VIEW pool;
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  ADMISSION_ALLOCATION_DESCRIPTION normalized;
  BOOLEAN correlated = FALSE;
#endif

  if (context == NULL || Args == NULL || Args->NumAllocations != 1u ||
      Args->pAllocationInfo == NULL ||
      Args->hResource != NULL)
    return STATUS_INVALID_PARAMETER;
  if (Args->PrivateDriverDataSize != 0u || Args->pPrivateDriverData != NULL) {
    if (Args->PrivateDriverDataSize != sizeof(*resourceData) ||
        Args->pPrivateDriverData == NULL ||
        !AdmissionPresentResourceDataValid(
            (const ADMISSION_PRESENT_RESOURCE_DATA *)Args->pPrivateDriverData))
      return STATUS_INVALID_PARAMETER;
    resourceData = (const ADMISSION_PRESENT_RESOURCE_DATA *)
        Args->pPrivateDriverData;
  }
  /* Resource grouping needs no additional KMD handle: the one allocation
     object below owns all private state and its existing open-count lifetime. */
  if (!AdmissionMemoryReady(&context->Memory))
    return STATUS_NOT_SUPPORTED;
  info = &Args->pAllocationInfo[0];
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  AdmissionRecordG1bAllocationInput(context->PhysicalDeviceObject,
                                    info->MinimumPageSize,
                                    info->RecommendedPageSize);
#endif
  if (info->pPrivateDriverData == NULL)
    return STATUS_INVALID_PARAMETER;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  r105Enabled = AdmissionR105ParsePrivate(
      info->pPrivateDriverData, info->PrivateDriverDataSize, &r105,
      &parsedDescription, &classId, &flags, &parseResult,
      AdmissionGeneralMaximumBytes(context));
  if (!r105Enabled)
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  if (info->PrivateDriverDataSize == sizeof(normalized) &&
      ((const ADMISSION_ALLOCATION_DESCRIPTION *)
           info->pPrivateDriverData)->Reserved ==
          ADMISSION_UMD_CORRELATION_COOKIE) {
    normalized = *(const ADMISSION_ALLOCATION_DESCRIPTION *)
        info->pPrivateDriverData;
    normalized.Reserved = 0u;
    correlated = TRUE;
    parseResult = AdmissionWin32AllocationCreateValidateEx(
        &normalized, sizeof(normalized), &parsedDescription,
        &classId, &flags, AdmissionGeneralMaximumBytes(context));
  } else {
    parseResult = AdmissionWin32AllocationCreateValidateEx(
        info->pPrivateDriverData, info->PrivateDriverDataSize,
        &parsedDescription, &classId, &flags,
        AdmissionGeneralMaximumBytes(context));
  }
#else
  parseResult = AdmissionWin32AllocationCreateValidateEx(
      info->pPrivateDriverData, info->PrivateDriverDataSize,
      &parsedDescription, &classId, &flags,
      AdmissionGeneralMaximumBytes(context));
#endif
  description = &parsedDescription;
  if (parseResult != AdmissionWin32TransportSuccess ||
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
      (classId != 0u &&
       (description->Size & (ADMISSION_ALLOCATION_ALIGNMENT - 1u)) != 0ULL) ||
#endif
      !AdmissionAllocationAlign64K(description->Size, &aligned) ||
      aligned > MAXSIZE_T)
    return STATUS_INVALID_PARAMETER;
  if (resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY) != 0u &&
       (description->CpuVisible != 0u ||
       !AdmissionScanoutFormatSupported(context,
                                        (D3DDDIFORMAT)description->Format) ||
       description->Type != (UINT)D3DKMDT_GDISURFACE_TEXTURE))
    return STATUS_INVALID_PARAMETER;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* RC23 stop gate: private leases are storage, not an authorized/coherent
   * shadow. Until cache/grants, ordered copies, shared generations and teardown
   * are integrated, refuse at this fallible boundary before reserving pages or
   * publishing a handle. In particular, SysmemSpill must not silently satisfy
   * a shadow request with scattered direct backing. Default/CPU maps stay on
   * their existing paths. See investigation/analysis/RC23-shadow-stop-gate.md. */
  if (context->SysmemShadow && classId == AgxWin32BufferClassGeneral &&
      description->CpuVisible == 0u &&
      (flags & AppleAgxWin32BufferGpuOnly) != 0u)
    return STATUS_NOT_SUPPORTED;
#endif
  allocation = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*allocation),
                               ADMISSION_POOL_TAG);
  if (allocation == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(allocation, sizeof(*allocation));
  if (!AdmissionAllocationCreate(description, &allocation->Object)) {
    ExFreePoolWithTag(allocation, ADMISSION_POOL_TAG);
    return STATUS_INVALID_PARAMETER;
  }
  allocation->Win32ClassId = classId;
  allocation->Win32Flags = flags;
  allocation->WrittenPrimary = resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY) != 0u;
  allocation->Presentation = resourceData != NULL && classId == 0u;
  allocation->SrgbEncoded = resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_SRGB_ENCODED) != 0u;
  /* rc110 (EXP2049): scanout admits only a plain linear description, never
   * an R105 native resource (its layout is the Mesa layer's), and only a
   * GPU-only 32-bpp GDI-surface texture in a broker format.  PITCH-1: that
   * class is the allocator's display class, whose pitch is 64-byte aligned
   * (render_allocation.h), so no scan-out-capable allocation carries a
   * stride the broker refuses. */
  allocation->ScanoutCapable =
      !r105Enabled &&
              AdmissionAllocationDisplayClass(description->Type,
                                              description->BytesPerPixel,
                                              description->CpuVisible) &&
              AdmissionScanoutFormatSupported(
                  context, (D3DDDIFORMAT)description->Format)
          ? 1u
          : 0u;
  allocation->NativeLayout = r105Enabled || classId != 0u ? 1u : 0u;
  AdmissionPresentResourceRefreshRate(resourceData,
                                      &allocation->PrimaryRefreshNumerator,
                                      &allocation->PrimaryRefreshDenominator);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  allocation->QualificationCookie = correlated
      ? ADMISSION_UMD_CORRELATION_COOKIE : 0u;
#endif
  /* EXP836: dxgkrnl admitted Mesa class BOs only with the class0 output
   * shape; page-size hints, MMU set and local-only placement were refused. */
  info->Alignment = (UINT)ADMISSION_ALLOCATION_ALIGNMENT;
  info->Size = (SIZE_T)aligned;
  /* Neither reported segment advertises PitchAlignment. */
  info->PitchAlignedSize = (SIZE_T)AdmissionAllocationPitchAlignedSize(
      aligned, 0u);
  info->HintedBank.Value = 0u;
  info->PreferredSegment.Value = 0u;
  info->PreferredSegment.SegmentId0 = ADMISSION_MEMORY_LOCAL_SEGMENT;
  info->SupportedReadSegmentSet = description->CpuVisible != 0u
                                      ? ADMISSION_CPU_VISIBLE_SEGMENT_SET
                                      : ADMISSION_LOCAL_SEGMENT_SET;
#if ADMISSION_GPUVA_G1B_ALLOCATION_HINT != 0
  /* The page-size trial constrains every affected allocation to the local
   * segment described with that slab size. System/aperture remains 4 KiB. */
  info->SupportedReadSegmentSet = ADMISSION_LOCAL_SEGMENT_SET;
#endif
  info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* EXP837-839: dxgkrnl backs CPU-visible class0 surfaces (CDD shadow/GDI
   * staging) with a section; VidMm bugchecked in VIDMM_GLOBAL::Rotate when
   * such an allocation was CPU-locked inside the CPU-visible memory segment
   * (kernel dump: section at global alloc +0xE0, NULL interface at +0xF0).
   * Keep them in the aperture, where section-backed surfaces are supported.
   * With Wom1GdiAccel=1 the CDD's STAGING_CPUVISIBLE surface is created
   * Protected (dxgkrnl DxgkCddCreateAllocation 0x14025bca0). That is again a
   * section with NULL at +0xF0 (dxgmms2 0x140085b38), and the lock path into
   * Rotate for a CPU-visible memory segment makes no exception for it, so it
   * belongs here as well, as D3DKMDT_GDISURFACETYPE demands ("in a cache-
   * coherent GPU aperture segment"). VidMm asks for 64 KiB pages
   * (SEC_64K_PAGES) for a section whose only segment is the aperture, and
   * those fill whole 16 KiB AGX groups; Wom1GdiSurface counts the groups that
   * were mapped and the ones that were not.
   * A present's staging surface is not one of them. Guest build 26100.9974,
   * by disassembly (dxgkrnl with symbols; dxgmms2 without, so its functions
   * go by address, image base 0x140000000):
   *  - VIDMM_GLOBAL::Rotate (dxgmms2 0x14009b540) loads the heap interface
   *    from global alloc +0xF0 and faults at +0x30 when it is NULL.
   *  - The backing store is made at allocation creation by dxgmms2
   *    0x140085fd0. It stores the heap interface at +0xF0 (0x1400860ac)
   *    unless bit 19 of the dword at +0x1C is set (0x14008604c); then it
   *    maps the section and +0xF0 stays NULL. Other ways to a NULL there:
   *    Protected, HardwareProtected, ExistingSysMem and ExistingKernelSysMem
   *    (this driver reports none of them for class0) and two bits set for a
   *    process with bit 8 of its flags (+0x198) only.
   *  - Bit 19 is set at one place (0x1400887cc), from bit 29 of the creation
   *    flags without ExistingSysMem. Bit 29 is the shared allocation: dxgkrnl
   *    CreateDriverAllocations sets it from D3DKMT CreateShared.
   *  - DXGDEVICE::CreateStagingSurface2 (0x1402716c0) zeroes the Flags of its
   *    D3DKM_CREATESTANDARDALLOCATION (+0x94) and passes no section; from
   *    these CreateStandardAllocation (0x140249630, +0x674) can set only
   *    CreateResource. ADAPTER_DISPLAY::CreateCddAllocations (0x1400fe348)
   *    creates the CDD's shadow with Flags 0x803: shared, hence the section.
   * This is a reading of one build's code, not a documented contract, and no
   * hardware run has locked this surface yet. Another build that shares it
   * would show the old bugcheck 0x7E in Rotate at the first windowed present;
   * Wom1PresentStagingOff=1 takes the surface away again. In practice a
   * CPU-visible Mesa class BO (below) has the same shape, and its CPU lock in
   * segment 3 works.
   * The aperture is no place for the surface: its 4 KiB system pages leave
   * 16 KiB AGX groups unmapped, so nothing could be copied in. dxgkrnl's
   * standard allocations carry no resource data (the DDI returns none). */
  presentStaging = classId == 0u && !r105Enabled && resourceData == NULL &&
      AdmissionAllocationPresentStaging(description);
  gdiSurface = classId == 0u && !r105Enabled && resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_GDI) != 0u;
  if (classId == 0u && description->CpuVisible != 0u && !presentStaging) {
    info->PreferredSegment.SegmentId0 = ADMISSION_MEMORY_APERTURE_SEGMENT;
    info->SupportedReadSegmentSet = ADMISSION_APERTURE_SEGMENT_SET;
    info->SupportedWriteSegmentSet = ADMISSION_APERTURE_SEGMENT_SET;
  }
  /* EXP1027/EXP1028: a CPU-visible Mesa class allocation is a UMD direct
   * buffer used by both the GPU and the CPU. It keeps the admitted EXP836
   * shape (CPU-visible set, local preferred): dxgkrnl refuses a local-only
   * CPU-visible class allocation (EXP1027: AllocateCb E_INVALIDARG). The local
   * segment is 16 KiB-contiguous and fully UAT-mapped; EXP1026 showed aperture
   * system backing hangs the GPU, so the preference is what places them. */
  /* M2-f2: with the KMD-populated pool (segment 3, Windows memory taken at
   * start, 16 KiB-contiguous by construction) these BOs live there; the
   * aperture stays the fallback a CPU-visible set keeps (EXP1027), and the
   * local segment is left out so VidMm never moves a BO between two memory
   * segments (no memory-to-memory transfer exists). The aperture cannot
   * leave the sets: dxgmms2 refuses a CPU-visible allocation without one
   * (EXP1027, EXP1266). At segment-3 exhaustion VidMm makes such a BO
   * resident in 4 KiB system pages the UAT cannot map, whether or not the
   * aperture is preferred and whatever its size (EXP1265-D, EXP1267,
   * EXP1268), and the submission using it is refused. Segment-3 capacity is
   * the mitigation (M2-f6). */
  /* M2-f10 (EXP1270): a CPU-invisible class BO (the D3D UMD's canonical copy
   * of a resource above 16 MiB) is VA-only as well and lives in segment 3
   * alone. Segment 2 is the fixed firmware reserve; 4 x 64 MiB targets
   * exhausted it. Without an aperture in its set VidMm evicts it to system
   * memory (paging TRANSFER) instead of making it resident there. */
  if (classId != 0u && (flags & AppleAgxWin32BufferGpuOnly) != 0u &&
      description->CpuVisible == 0u && aligned >= (16ULL << 20)) {
    const ULONGLONG local_min = AdmissionLocalPlacementMinBytes(context);
    localPlacement = local_min != 0ULL && aligned >= local_min;
  }
  /* D1 (EXP3282, EXP3279, EXP3283): a D3D9On12 game keeps 13 full-screen
   * render targets, all of them presentation allocations. In segment 2 they
   * filled the fixed reserve, VidMm found no place for a page of a running
   * device ("Unrecoverable page in failure") and marked the device in error.
   * User mode asks for the pool when the runtime did not mark the heap as a
   * primary. Such a surface is reached through GPU VAs only (render, the
   * present blt of a virtual-addressing context, DWM's shared open), as the
   * class BOs and the staging surface already there. Segment 2 alone is what
   * a flip may scan out (scanout_windows.c, mpo_windows.c), so it is not
   * ScanoutCapable, not even in the fallback: user mode answers "no direct
   * flip" for it either way. Fallback: a pool that is absent or, after its
   * own reclaim and pressure wait, has no memory for it leaves the surface in
   * segment 2 with the shape it had there before this change.
   * Wom1GdiAccel: the GDI surfaces the CPU never sees (one texture for each
   * window) are of this kind, reached by the GDI commands, the present blt
   * and DWM through GPU VAs. */
  poolTarget = classId == 0u && !r105Enabled && resourceData != NULL &&
      (resourceData->Flags & ADMISSION_PRESENT_RESOURCE_POOL) != 0u &&
      description->CpuVisible == 0u;
  if (poolTarget) allocation->ScanoutCapable = 0u;
  if ((classId != 0u || presentStaging || poolTarget) && !localPlacement &&
#ifdef APPLE_AGX_NATIVE_STAGING
      info->PrivateDriverDataSize != sizeof(ADMISSION_NATIVE_STAGING_ALLOCATION) &&
#endif
      AdmissionMemoryPoolView(context, &pool)) {
    /* M2-f5: the pages this allocation may occupy in segment 3 are taken
     * from Windows now, so its later placement (UpdatePageTable, also from
     * the paging process) never fails for memory. Microsoft
     * (DxgkDdiCreateAllocation): STATUS_NO_MEMORY when memory the call needs
     * cannot be allocated; the runtime reports E_OUTOFMEMORY. */
    if (AdmissionMemoryPoolReserve(context, aligned)) {
      allocation->PoolReserved = aligned;
    } else if (!poolTarget) {
      if (presentStaging)
        AdmissionNotePresentStaging(context,
            AdmissionPresentStagingCreateRefused, 0u, STATUS_NO_MEMORY,
            NULL, 0u);
      (void)AdmissionAllocationDestroy(&allocation->Object);
      ExFreePoolWithTag(allocation, ADMISSION_POOL_TAG);
      return STATUS_NO_MEMORY;
    }
  }
  if (allocation->PoolReserved != 0u) {
    info->PreferredSegment.Value = 0u;
    info->PreferredSegment.SegmentId0 = ADMISSION_MEMORY_POOL_SEGMENT;
    info->SupportedReadSegmentSet = ADMISSION_POOL_SEGMENT_SET;
    if (description->CpuVisible != 0u) {
      info->PreferredSegment.SegmentId1 = ADMISSION_MEMORY_APERTURE_SEGMENT;
      info->SupportedReadSegmentSet |= ADMISSION_APERTURE_SEGMENT_SET;
    }
    info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
  }
#endif
  /* T7h: only the explicit GPU-only request excludes aperture residency.
   * The validator requires General, LOCAL and CpuVisible=0. Without a pool,
   * segment 2 is the native-leaf firmware reserve. CPU-visible policy above
   * remains the EXP1028/C75c shape. */
  if ((flags & AppleAgxWin32BufferGpuOnly) != 0u) {
    info->PreferredSegment.Value = 0u;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    info->PreferredSegment.SegmentId0 = allocation->PoolReserved != 0u
        ? ADMISSION_MEMORY_POOL_SEGMENT : ADMISSION_MEMORY_LOCAL_SEGMENT;
    info->SupportedReadSegmentSet = allocation->PoolReserved != 0u
        ? ADMISSION_POOL_SEGMENT_SET : ADMISSION_LOCAL_SEGMENT_SET;
#else
    info->PreferredSegment.SegmentId0 = ADMISSION_MEMORY_LOCAL_SEGMENT;
    info->SupportedReadSegmentSet = ADMISSION_LOCAL_SEGMENT_SET;
#endif
    info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
  }
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* RC13: allow VidMm to spill GPU-only General BOs into its existing
   * system-memory aperture when segment 3 has no placement. Preserve the
   * pool reservation: VidMm may still page this allocation into any local
   * slot. This is an opt-in placement experiment, not a contiguous-page
   * guarantee. The existing 4K/64K decoder only publishes complete aligned
   * 16K physical groups; scattered groups remain unmapped and fail the
   * native-coverage gate before submission. CPU-visible BOs are unchanged. */
  if (context->SysmemSpill && classId == AgxWin32BufferClassGeneral &&
      description->CpuVisible == 0u &&
      (flags & AppleAgxWin32BufferGpuOnly) != 0u &&
      allocation->PoolReserved != 0u) {
    info->PreferredSegment.SegmentId1 = ADMISSION_MEMORY_APERTURE_SEGMENT;
    info->SupportedReadSegmentSet |= ADMISSION_APERTURE_SEGMENT_SET;
    info->SupportedWriteSegmentSet = info->SupportedReadSegmentSet;
  }
#endif
  info->EvictionSegmentSet = 0u;
  info->hAllocation = allocation;
  info->FlagsWddm2.Value = 0u;
  info->FlagsWddm2.CpuVisible = description->CpuVisible != 0u;
  /* EXP1027: CPU-visible Mesa class allocations are GPU-accessed direct
   * buffers, mostly CPU write-only: keep the default write-combined mapping
   * (DXGK_ALLOCATIONINFOFLAGS_WDDM2_0: never Cached for write-only). */
  /* M2-c: AGX renders through GPU virtual addresses only. Microsoft ("GPU
   * Segments"): set AccessedPhysically only for allocations a rendering engine
   * accesses physically -- it makes VidMm place them contiguously in a memory
   * segment and map them into the aperture whenever resident in system
   * memory. EXP836 admitted write set 0x3 with it set and never tested it
   * clear. Class0 surfaces (CDD/GDI staging, primaries) keep it. */
  info->FlagsWddm2.AccessedPhysically = classId == 0u;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (poolTarget) {
    if (allocation->PoolReserved != 0u)
      info->FlagsWddm2.AccessedPhysically = 0u;
    if (!gdiSurface) /* D1's receipt counts render targets */
      AdmissionLocalChargeTarget(context, aligned,
                                 allocation->PoolReserved != 0u);
  }
  /* Every GDI context of this driver addresses its surfaces by GPU VA. */
  if (gdiSurface) {
    info->FlagsWddm2.AccessedPhysically = 0u;
    /* STAGING_CPUVISIBLE and EXISTINGSYSMEM: GDI draws there with the CPU,
     * reads there, and the bounce copy reads there. The WDK wants them in a
     * cache-coherent aperture (AdmissionGdiAccelCaps). */
    info->FlagsWddm2.Cached = description->CpuVisible != 0u;
  }
  /* The present blt addresses its staging surface through the GPU VA. */
  if (presentStaging) {
    info->FlagsWddm2.AccessedPhysically = 0u;
    AdmissionNotePresentStaging(context,
        allocation->PoolReserved != 0u ? AdmissionPresentStagingCreatedPool
                                       : AdmissionPresentStagingCreatedLocal,
        0u, STATUS_SUCCESS, NULL, 0u);
  }
#endif
  info->pAllocationUsageHint = NULL;
  info->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  info->Flags2.Value = 0u;
  info->PhysicalAdapterIndex = 0u;
#ifdef APPLE_AGX_NATIVE_STAGING
  if (info->PrivateDriverDataSize == sizeof(ADMISSION_NATIVE_STAGING_ALLOCATION)) {
    const ADMISSION_NATIVE_STAGING_ALLOCATION *native =
        (const ADMISSION_NATIVE_STAGING_ALLOCATION *)info->pPrivateDriverData;
    if (resourceData != NULL || !AdmissionNativeStagingBind(context,
          native->Token, native->Offset, aligned, &allocation->NativeStagingBinding)) {
      info->hAllocation = NULL;
      (void)AdmissionAllocationDestroy(&allocation->Object);
      ExFreePoolWithTag(allocation, ADMISSION_POOL_TAG);
      return STATUS_INVALID_PARAMETER;
    }
    /* The original pinned MDL supplies the physical pages. VidMm receives
     * its user VA as pSystemMem and may only map that system backing. There
     * is no second segment-3 promise or local copy to migrate into. */
    info->PreferredSegment.Value = 0u;
    info->PreferredSegment.SegmentId0 = ADMISSION_MEMORY_APERTURE_SEGMENT;
    info->SupportedReadSegmentSet = ADMISSION_APERTURE_SEGMENT_SET;
    info->SupportedWriteSegmentSet = ADMISSION_APERTURE_SEGMENT_SET;
    info->FlagsWddm2.ExistingSysMem = 1u;
    info->FlagsWddm2.AccessedPhysically = 0u;
  }
#endif
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* D1: a back buffer (or a D3D10/11 shared surface) has no other place than
   * segment 2. All are recorded; refused is a scan-out primary that can never
   * be resident with the other primaries of its process.
   * dxgkrnl's own standard allocations carry no resource data, but for the
   * GDI surfaces of Wom1GdiAccel=1 that found no room in the pool. */
  if (classId == 0u && !r105Enabled && resourceData != NULL &&
      description->CpuVisible == 0u &&
      info->SupportedWriteSegmentSet == ADMISSION_LOCAL_SEGMENT_SET &&
      !AdmissionLocalChargeBegin(context, allocation, aligned)) {
    info->hAllocation = NULL;
    (void)AdmissionAllocationDestroy(&allocation->Object);
    ExFreePoolWithTag(allocation, ADMISSION_POOL_TAG);
    return STATUS_NO_MEMORY;
  }
  if (r105Enabled) {
    AdmissionR105Apply(info, &r105);
    AdmissionR105RecordEcho(context->PhysicalDeviceObject, &r105, classId,
                            ((const ADMISSION_WIN32_ALLOCATION_CREATE *)
                                 info->pPrivateDriverData)->Reserved[1], info);
  }
  if (gdiSurface) {
    allocation->GdiType = description->Type;
    allocation->GdiSegment = info->PreferredSegment.SegmentId0;
    AdmissionNoteGdiSurface(context, AdmissionGdiCreated, allocation->GdiType,
        allocation->GdiSegment, aligned, STATUS_SUCCESS, NULL, 0u);
  }
#endif
  return STATUS_SUCCESS;
}

static VOID AdmissionAllocationLifeCreate(ADMISSION_CONTEXT *Context,
    const DXGKARG_CREATEALLOCATION *Args) {
  const DXGK_ALLOCATIONINFO *info = &Args->pAllocationInfo[0];
  const ADMISSION_ALLOCATION_HANDLE *allocation =
      (const ADMISSION_ALLOCATION_HANDLE *)info->hAllocation;
  ADMISSION_ALLOCATION_LIFE_ENTRY *e;
  if (allocation == NULL) return;
  e = AdmissionAllocationLifeSlot(Context, 1u, info->hAllocation);
  e->Bytes = info->Size;
  e->Width = allocation->Object.Description.Width;
  e->Height = allocation->Object.Description.Height;
  e->Format = allocation->Object.Description.Format;
  e->Type = allocation->Object.Description.Type;
  e->ClassId = allocation->Win32ClassId;
  e->Flags = (allocation->Object.Description.CpuVisible ? 1u : 0u) |
      (allocation->WrittenPrimary ? 2u : 0u) |
      (allocation->Presentation ? 4u : 0u) |
      ((info->PreferredSegment.SegmentId0 & 0xffu) << 8) |
      ((info->SupportedReadSegmentSet & 0xffu) << 16);
  e->CreateFlags = Args->Flags.Value;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCreateAllocation(
    HANDLE Adapter, DXGKARG_CREATEALLOCATION *Args) {
  NTSTATUS status = AdmissionCreateAllocationImpl(Adapter, Args);
  if (NT_SUCCESS(status))
    AdmissionAllocationLifeCreate((ADMISSION_CONTEXT *)Adapter, Args);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0 || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
#endif
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  AdmissionRecordG1bDdiFailure(
      context == NULL ? NULL : context->PhysicalDeviceObject, 2u, status);
#endif
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionRecordGpuvaG3DmaCreate(
      context == NULL ? NULL : context->PhysicalDeviceObject, Args, status);
#endif
  return status;
}

static NTSTATUS AdmissionDestroyAllocationImpl(
    HANDLE Adapter, const DXGKARG_DESTROYALLOCATION *Args) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  UINT index;
  if (context == NULL || Args == NULL || Args->hResource != NULL ||
      Args->NumAllocations == 0u || Args->pAllocationList == NULL)
    return STATUS_INVALID_PARAMETER;
  for (index = 0u; index < Args->NumAllocations && index < 8u; ++index)
    (void)AdmissionAllocationLifeSlot(context, 2u, Args->pAllocationList[index]);
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_ALLOCATION_HANDLE *allocation =
        (ADMISSION_ALLOCATION_HANDLE *)Args->pAllocationList[index];
    if (allocation == NULL ||
        allocation->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC)
      return STATUS_DEVICE_BUSY;
  }
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_ALLOCATION_HANDLE *allocation =
        (ADMISSION_ALLOCATION_HANDLE *)Args->pAllocationList[index];
    NTSTATUS retire = AdmissionScanoutRetireAllocation(
        context, &allocation->Object);
    if (!NT_SUCCESS(retire))
      return retire;
  }
#endif
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_ALLOCATION_HANDLE *allocation =
        (ADMISSION_ALLOCATION_HANDLE *)Args->pAllocationList[index];
    if (allocation->Object.OpenCount != 0u)
      return STATUS_DEVICE_BUSY;
  }
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_ALLOCATION_HANDLE *allocation =
        (ADMISSION_ALLOCATION_HANDLE *)Args->pAllocationList[index];
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    AdmissionGpuvaG3InvalidateAllocation(context, allocation);
    /* M2-f3: the segment-3 placement ends with the allocation. */
    AdmissionMemoryPoolForget(context, &allocation->PoolPlacement);
    /* M2-f5: so does its reservation. */
    AdmissionMemoryPoolUnreserve(context, allocation->PoolReserved);
    AdmissionLocalChargeEnd(context, allocation);
    if (allocation->GdiType != 0u) {
      ULONGLONG bytes = 0ULL;
      (void)AdmissionAllocationAlign64K(allocation->Object.Description.Size,
                                        &bytes);
      AdmissionNoteGdiSurface(context, AdmissionGdiDestroyed,
          allocation->GdiType, allocation->GdiSegment, bytes, STATUS_SUCCESS,
          NULL, 0u);
    }
#endif
#ifdef APPLE_AGX_NATIVE_STAGING
    AdmissionNativeStagingUnbind(allocation->NativeStagingBinding);
#endif
    (void)AdmissionAllocationDestroy(&allocation->Object);
    ExFreePoolWithTag(allocation, ADMISSION_POOL_TAG);
  }
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionMemoryPoolReclaim(context);
#endif
  return STATUS_SUCCESS;
}

/* Diagnostic only: the existing body and every return status remain unchanged.
 * Counters do not issue waits, registry/MMIO writes or other callbacks. */
_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyAllocation(
    HANDLE Adapter, const DXGKARG_DESTROYALLOCATION *Args) {
  NTSTATUS status;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_DWM_DDI_EVENT event;
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  BOOLEAN selectedPrimary = FALSE;
  UINT index;
  RtlZeroMemory(&event, sizeof(event));
  event.Kind = AdmissionDwmDdiDestroyAllocationEnter;
  event.ProcessId = (ULONGLONG)(ULONG_PTR)PsGetCurrentProcessId();
  event.ThreadId = (ULONGLONG)(ULONG_PTR)PsGetCurrentThreadId();
  if (Args != NULL) {
    event.AllocationCount = Args->NumAllocations;
    event.Flags = Args->Flags.Value;
    if (Args->hResource == NULL && Args->NumAllocations != 0u &&
        Args->pAllocationList != NULL)
      event.Allocation = (ULONGLONG)(ULONG_PTR)Args->pAllocationList[0];
    /* Compare opaque handles only. Do not dereference an allocation after its
     * destruction, and do not change the admission or retirement decision.
     * The immutable source receipt is published with state 2 and a barrier. */
    if (context != NULL && Args->hResource == NULL &&
        Args->pAllocationList != NULL &&
        InterlockedCompareExchange(&context->SourceAddressReceiptState, 2, 2) == 2) {
      KeMemoryBarrier();
      for (index = 0u; index < Args->NumAllocations; ++index)
        if ((ULONGLONG)(ULONG_PTR)Args->pAllocationList[index] ==
            context->SourceAddressReceipt.Allocation) {
          selectedPrimary = TRUE;
          break;
        }
      if (selectedPrimary)
        InterlockedIncrement(&context->SelectedPrimaryDestroyEnter);
    }
  }
  if (context != NULL) {
    event.SourceCount = (UINT)InterlockedCompareExchange(
        &context->SelectedPrimaryDestroyEnter, 0, 0);
    event.DestinationCount = (UINT)InterlockedCompareExchange(
        &context->SelectedPrimaryDestroySuccess, 0, 0);
    event.Fence = (ULONGLONG)(ULONG)InterlockedCompareExchange(
        &context->SelectedPrimaryDestroyFailure, 0, 0);
  }
  AdmissionDwmDdiProbeRecordWindows((ADMISSION_CONTEXT *)Adapter, &event);
#endif
  if (Args != NULL && Args->pAllocationList != NULL) {
    UINT ended;
    for (ended = 0u; ended < Args->NumAllocations; ++ended)
      AdmissionScanoutForget((ADMISSION_CONTEXT *)Adapter,
                             Args->pAllocationList[ended], TRUE);
  }
  status = AdmissionDestroyAllocationImpl(Adapter, Args);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  /* Keep the first bounded failure after the last-event DWM probe advances. */
  AdmissionRecordG1bDdiFailure(
      context == NULL ? NULL : context->PhysicalDeviceObject, 6u, status);
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  event.Kind = AdmissionDwmDdiDestroyAllocationExit;
  event.Status = (ULONG)status;
  if (context != NULL) {
    if (selectedPrimary)
      InterlockedIncrement(NT_SUCCESS(status) ?
          &context->SelectedPrimaryDestroySuccess :
          &context->SelectedPrimaryDestroyFailure);
    event.DestinationCount = (UINT)InterlockedCompareExchange(
        &context->SelectedPrimaryDestroySuccess, 0, 0);
    event.Fence = (ULONGLONG)(ULONG)InterlockedCompareExchange(
        &context->SelectedPrimaryDestroyFailure, 0, 0);
  }
  AdmissionDwmDdiProbeRecordWindows((ADMISSION_CONTEXT *)Adapter, &event);
#endif
  return status;
}

static NTSTATUS AdmissionDescribeAllocationImpl(
    HANDLE Adapter, DXGKARG_DESCRIBEALLOCATION *Args) {
  ADMISSION_ALLOCATION_HANDLE *allocation;
  if (Adapter == NULL || Args == NULL)
    return STATUS_INVALID_PARAMETER;
  allocation = (ADMISSION_ALLOCATION_HANDLE *)Args->hAllocation;
  if (allocation == NULL ||
      !AdmissionAllocationDescriptionValid(&allocation->Object.Description))
    return STATUS_INVALID_PARAMETER;
  Args->Width = allocation->Object.Description.Width;
  Args->Height = allocation->Object.Description.Height;
  Args->Format = (D3DDDIFORMAT)allocation->Object.Description.Format;
  RtlZeroMemory(&Args->MultisampleMethod, sizeof(Args->MultisampleMethod));
  /* DXGDEVICE::SetDisplayMode denies a primary whose rate differs from the
   * current mode (EXP954); report the rate the primary was created with. */
  Args->RefreshRate.Numerator = allocation->PrimaryRefreshNumerator;
  Args->RefreshRate.Denominator = allocation->PrimaryRefreshDenominator;
  Args->PrivateDriverFormatAttribute = 0u;
  Args->Flags.Value = 0u;
  Args->Rotation = D3DDDI_ROTATION_IDENTITY;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiDescribeAllocation(
    HANDLE Adapter, DXGKARG_DESCRIBEALLOCATION *Args) {
  NTSTATUS status = AdmissionDescribeAllocationImpl(Adapter, Args);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  AdmissionRecordG1bDdiFailure(
      context == NULL ? NULL : context->PhysicalDeviceObject, 3u, status);
#endif
  return status;
}

static NTSTATUS AdmissionOpenAllocationImpl(
    HANDLE Device, const DXGKARG_OPENALLOCATION *Args) {
  ADMISSION_DEVICE *device = (ADMISSION_DEVICE *)Device;
  ADMISSION_CONTEXT *adapter;
  DXGKARGCB_RELEASEHANDLEDATA reference;
  NTSTATUS status = STATUS_INVALID_PARAMETER;
  ULONG guard = AdmissionOpenAllocationGuardArgs;
  UINT index;
  BOOLEAN trace;

#define OPEN_ALLOCATION_RETURN(value, result)                                \
  do {                                                                       \
    NTSTATUS openStatus = (result);                                          \
    AdmissionOpenAllocationTraceResult(adapter, trace, (value), openStatus); \
    return openStatus;                                                       \
  } while (0)

  if (device == NULL || device->Object.Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      device->Object.Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  adapter = CONTAINING_RECORD(device->Object.Adapter, ADMISSION_CONTEXT,
                              ObjectAdapter);
  trace = AdmissionOpenAllocationTraceBegin(adapter, device, Args);
  if (Args == NULL || Args->NumAllocations == 0u ||
      Args->pOpenAllocation == NULL ||
      ((Args->pPrivateDriverData == NULL) !=
       (Args->PrivateDriverSize == 0u)) ||
      (Args->pPrivateDriverData != NULL &&
       (Args->PrivateDriverSize != sizeof(ADMISSION_PRESENT_RESOURCE_DATA) ||
        !AdmissionPresentResourceDataValid(
            (const ADMISSION_PRESENT_RESOURCE_DATA *)Args->pPrivateDriverData))))
    OPEN_ALLOCATION_RETURN(AdmissionOpenAllocationGuardArgs,
                           STATUS_INVALID_PARAMETER);
  if (!adapter->InterfaceValid ||
      adapter->Interface.DxgkCbAcquireHandleData == NULL ||
      adapter->Interface.DxgkCbReleaseHandleData == NULL)
    OPEN_ALLOCATION_RETURN(AdmissionOpenAllocationGuardInterface,
                           STATUS_INVALID_DEVICE_STATE);
  RtlZeroMemory(&reference, sizeof(reference));
  reference.Type = DXGK_HANDLE_ALLOCATION;
  for (index = 0u; index < Args->NumAllocations; ++index) {
    DXGK_OPENALLOCATIONINFO *info = &Args->pOpenAllocation[index];
    DXGKARGCB_GETHANDLEDATA query;
    const ADMISSION_ALLOCATION_DESCRIPTION *description;
    ADMISSION_ALLOCATION_DESCRIPTION parsedDescription;
    ADMISSION_WIN32_TRANSPORT_RESULT parseResult;
    APPLE_AGX_U32 classId = 0u;
    APPLE_AGX_U32 flags = 0u;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
    ADMISSION_R105_OVERRIDE openR105;
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    const ADMISSION_ALLOCATION_DESCRIPTION *submittedDescription;
    ADMISSION_ALLOCATION_DESCRIPTION normalized;
#endif
    ADMISSION_ALLOCATION_HANDLE *allocation;
    ADMISSION_OPEN_ALLOCATION *opened;
    if (info->hDeviceSpecificAllocation != NULL ||
        info->pPrivateDriverData == NULL) {
      guard = AdmissionOpenAllocationGuardPrivate;
      goto Rollback;
    }
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    submittedDescription = NULL;
#endif
    if (!AdmissionR105ParsePrivate(
            info->pPrivateDriverData, info->PrivateDriverDataSize,
            &openR105, &parsedDescription, &classId, &flags, &parseResult,
            AdmissionGeneralMaximumBytes(adapter)))
#endif
    {
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    submittedDescription = info->PrivateDriverDataSize ==
        sizeof(ADMISSION_ALLOCATION_DESCRIPTION)
        ? (const ADMISSION_ALLOCATION_DESCRIPTION *)info->pPrivateDriverData
        : NULL;
    if (submittedDescription != NULL &&
        submittedDescription->Reserved == ADMISSION_UMD_CORRELATION_COOKIE) {
      normalized = *submittedDescription;
      normalized.Reserved = 0u;
      parseResult = AdmissionWin32AllocationCreateValidateEx(
          &normalized, sizeof(normalized), &parsedDescription,
          &classId, &flags, AdmissionGeneralMaximumBytes(adapter));
    } else {
      parseResult = AdmissionWin32AllocationCreateValidateEx(
          info->pPrivateDriverData, info->PrivateDriverDataSize,
          &parsedDescription, &classId, &flags,
          AdmissionGeneralMaximumBytes(adapter));
    }
#else
    parseResult = AdmissionWin32AllocationCreateValidateEx(
        info->pPrivateDriverData, info->PrivateDriverDataSize,
        &parsedDescription, &classId, &flags,
        AdmissionGeneralMaximumBytes(adapter));
#endif
    }
    if (parseResult != AdmissionWin32TransportSuccess) {
      guard = AdmissionOpenAllocationGuardPrivate;
      goto Rollback;
    }
    description = &parsedDescription;
    /* hAllocation is a dxgkrnl token, not the KMD object returned at Create. */
    RtlZeroMemory(&query, sizeof(query));
    query.hObject = info->hAllocation;
    query.Type = DXGK_HANDLE_ALLOCATION;
    allocation = (ADMISSION_ALLOCATION_HANDLE *)
        adapter->Interface.DxgkCbAcquireHandleData(
            &query, &reference.ReleaseHandle);
    if (allocation == NULL || reference.ReleaseHandle == NULL ||
        allocation->Object.Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC) {
      status = STATUS_INVALID_HANDLE;
      guard = AdmissionOpenAllocationGuardAcquire;
      goto Rollback;
    }
    if (!AdmissionAllocationDescriptionValid(description) ||
#ifdef APPLE_AGX_NATIVE_STAGING
        (allocation->NativeStagingBinding && !AdmissionNativeStagingOwns(
            allocation->NativeStagingBinding, adapter, device->GpuvaG3Process)) ||
#endif
        !AdmissionAllocationDescriptionValid(&allocation->Object.Description) ||
        RtlCompareMemory(description, &allocation->Object.Description,
                         sizeof(*description)) != sizeof(*description) ||
        allocation->Win32ClassId != classId ||
        allocation->Win32Flags != flags ||
        allocation->WrittenPrimary !=
            ((Args->pPrivateDriverData != NULL &&
              (((const ADMISSION_PRESENT_RESOURCE_DATA *)Args->pPrivateDriverData)->Flags &
               ADMISSION_PRESENT_RESOURCE_WRITTEN_PRIMARY) != 0u) ? 1u : 0u) ||
        !AdmissionAllocationOpen(&allocation->Object)) {
      guard = AdmissionOpenAllocationGuardDescription;
      goto Rollback;
    }
    opened = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*opened),
                             ADMISSION_POOL_TAG);
    if (opened == NULL) {
      (void)AdmissionAllocationClose(&allocation->Object);
      guard = AdmissionOpenAllocationGuardPool;
      goto Rollback;
    }
    RtlZeroMemory(opened, sizeof(*opened));
    opened->Magic = ADMISSION_OPEN_ALLOCATION_MAGIC;
    opened->Device = device;
    opened->RuntimeAllocation = info->hAllocation;
    opened->Allocation = &allocation->Object;
    opened->ReadOnly = Args->Flags.ReadOnly ? TRUE : FALSE;
    opened->Win32Generation = (ULONG)InterlockedCompareExchange(
        &device->Win32Generation, 0, 0);
    opened->Win32ClassId = allocation->Win32ClassId;
    opened->Win32Flags = allocation->Win32Flags;
    opened->NativeLayout = allocation->NativeLayout;
    info->hDeviceSpecificAllocation = opened;
    ++device->Object.AllocationCount;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    AdmissionUmdRenderTraceArm(adapter);
    if (submittedDescription != NULL &&
        allocation->QualificationCookie == ADMISSION_UMD_CORRELATION_COOKIE &&
        submittedDescription->Reserved == ADMISSION_UMD_CORRELATION_COOKIE) {
      InterlockedExchange(&adapter->PagingCorrelationArmed, 1);
    }
#endif
    /* The returned binding follows Close-before-Destroy lifetime. Only this
       lookup needs the transient dxgkrnl reference; do not retain a cycle. */
    adapter->Interface.DxgkCbReleaseHandleData(reference);
    reference.ReleaseHandle = NULL;
  }
  OPEN_ALLOCATION_RETURN(AdmissionOpenAllocationGuardAccepted,
                         STATUS_SUCCESS);

Rollback:
  if (reference.ReleaseHandle != NULL)
    adapter->Interface.DxgkCbReleaseHandleData(reference);
  while (index != 0u) {
    ADMISSION_OPEN_ALLOCATION *opened;
    --index;
    opened = (ADMISSION_OPEN_ALLOCATION *)
        Args->pOpenAllocation[index].hDeviceSpecificAllocation;
    if (opened != NULL) {
      (void)AdmissionAllocationClose(opened->Allocation);
      opened->Magic = 0u;
      ExFreePoolWithTag(opened, ADMISSION_POOL_TAG);
      Args->pOpenAllocation[index].hDeviceSpecificAllocation = NULL;
      --device->Object.AllocationCount;
    }
  }
  AdmissionOpenAllocationTraceResult(adapter, trace, guard, status);
  return status;
#undef OPEN_ALLOCATION_RETURN
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiOpenAllocation(
    HANDLE Device, const DXGKARG_OPENALLOCATION *Args) {
  NTSTATUS status = AdmissionOpenAllocationImpl(Device, Args);
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0 || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_DEVICE *device = (ADMISSION_DEVICE *)Device;
  ADMISSION_CONTEXT *adapter = NULL;
  if (device != NULL && device->Object.Magic == ADMISSION_OBJECT_DEVICE_MAGIC &&
      device->Object.Adapter != NULL)
    adapter = CONTAINING_RECORD(device->Object.Adapter, ADMISSION_CONTEXT,
                                ObjectAdapter);
#endif
#if ADMISSION_GPUVA_G1B_PAGE_PROFILE != 0
  AdmissionRecordG1bDdiFailure(
      adapter == NULL ? NULL : adapter->PhysicalDeviceObject, 4u, status);
#endif
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionRecordGpuvaG3DmaOpen(
      adapter == NULL ? NULL : adapter->PhysicalDeviceObject, Args, status);
#endif
  return status;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCloseAllocation(
    HANDLE Device, const DXGKARG_CLOSEALLOCATION *Args) {
  ADMISSION_DEVICE *device = (ADMISSION_DEVICE *)Device;
  UINT index;
  if (device == NULL || device->Object.Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      Args == NULL || Args->NumAllocations == 0u ||
      Args->pOpenHandleList == NULL)
    return STATUS_INVALID_PARAMETER;
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_OPEN_ALLOCATION *opened =
        (ADMISSION_OPEN_ALLOCATION *)Args->pOpenHandleList[index];
    if (opened == NULL || opened->Magic != ADMISSION_OPEN_ALLOCATION_MAGIC ||
        opened->Device != device || opened->Allocation == NULL ||
        opened->Allocation->OpenCount == 0u)
      return STATUS_INVALID_PARAMETER;
  }
  for (index = 0u; index < Args->NumAllocations; ++index) {
    ADMISSION_OPEN_ALLOCATION *opened =
        (ADMISSION_OPEN_ALLOCATION *)Args->pOpenHandleList[index];
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    ADMISSION_CONTEXT *adapter = CONTAINING_RECORD(
        device->Object.Adapter, ADMISSION_CONTEXT, ObjectAdapter);
    ADMISSION_ALLOCATION_HANDLE *owner = CONTAINING_RECORD(
        opened->Allocation, ADMISSION_ALLOCATION_HANDLE, Object);
    if (owner->QualificationCookie == ADMISSION_UMD_CORRELATION_COOKIE) {
      InterlockedExchange(&adapter->PagingCorrelationArmed, 0);
    }
    AdmissionUmdRenderTraceDisarm(adapter);
#endif
    (void)AdmissionAllocationClose(opened->Allocation);
    opened->Magic = 0u;
    ExFreePoolWithTag(opened, ADMISSION_POOL_TAG);
    --device->Object.AllocationCount;
  }
  return STATUS_SUCCESS;
}
