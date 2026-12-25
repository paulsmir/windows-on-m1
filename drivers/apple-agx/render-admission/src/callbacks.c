#include "apple_agx_g4_preflight.h"
#include "render_admission.h"
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#include "apple_agx_gpuva_g3_caps.h"
#include "render_job_timing.h"
#endif

#define UNUSED(value) UNREFERENCED_PARAMETER(value)
#define FAIL2(name, type1, arg1, type2, arg2)                                 \
  _Use_decl_annotations_ NTSTATUS name(type1 arg1, type2 arg2) {             \
    UNUSED(arg1);                                                             \
    UNUSED(arg2);                                                             \
    return STATUS_NOT_SUPPORTED;                                              \
  }

_Use_decl_annotations_ NTSTATUS AdmissionDdiNotifyAcpiEvent(
    PVOID MiniportDeviceContext, DXGK_EVENT_TYPE EventType, ULONG Event,
    PVOID Argument, PULONG AcpiFlags) {
  UNUSED(MiniportDeviceContext);
  UNUSED(EventType);
  UNUSED(Event);
  UNUSED(Argument);
  if (AcpiFlags != NULL)
    *AcpiFlags = 0;
  return STATUS_NOT_SUPPORTED;
}

/* C1: DXGK_BRIGHTNESS_INTERFACE v1/v2 when the broker advertises
 * CAP_BRIGHTNESS on a started device (brightness_windows.c); every other
 * interface is refused.  Each request (GUID, Size, Version, DeviceUid) and
 * its answer is recorded in Wom1QueryInterface.  PASSIVE_LEVEL
 * (dispmprt.h). */
_Use_decl_annotations_ NTSTATUS AdmissionDdiQueryInterface(
    PVOID MiniportDeviceContext, PQUERY_INTERFACE QueryInterface) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)MiniportDeviceContext;
  NTSTATUS status = AdmissionBrightnessQueryInterface(context, QueryInterface);

  AdmissionRecordQueryInterface(context, QueryInterface, status);
  return status;
}

_Use_decl_annotations_ VOID AdmissionDdiControlEtwLogging(
    BOOLEAN Enable, ULONG Flags, UCHAR Level) {
  UNUSED(Enable);
  UNUSED(Flags);
  UNUSED(Level);
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCreateDevice(
    HANDLE Adapter, DXGKARG_CREATEDEVICE *Args) {
  ADMISSION_CONTEXT *adapter = (ADMISSION_CONTEXT *)Adapter;
  ADMISSION_DEVICE *device;
  ULONG flags;

/* Each refusal is named in Wom1DeviceGate: the runtimes hide it (OpenGL falls
 * back to software, D3D12 throws before the UMD sees a device). */
#define CREATE_DEVICE_REFUSE(Reason, Status) do { \
    AdmissionRecordDeviceGate(adapter, Args, (Reason), (Status)); \
    return (Status); } while (0)
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionRecordGpuvaG3DeviceInput(
      adapter == NULL ? NULL : adapter->PhysicalDeviceObject, Args,
      KeGetCurrentIrql());
#endif
  if (adapter == NULL || Args == NULL)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_ARGUMENTS,
                         STATUS_INVALID_PARAMETER);
  if (!adapter->Started)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_NOT_STARTED,
                         STATUS_INVALID_PARAMETER);
#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (Args->Pasid != 0 || Args->hKmdProcess != NULL)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_ARGUMENTS,
                         STATUS_INVALID_PARAMETER);
#else
  /* PASID is OS-owned process metadata, not an SVM requirement on this GPU. */
#endif
  flags = Args->Flags.Value;
  if ((flags & ~ADMISSION_DEVICE_VALID_FLAGS) != 0u)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_FLAGS, STATUS_NOT_SUPPORTED);
  /* VidSch supplies no runtime device handle for its SystemDevice. The
   * returned driver-owned object still has the normal lifetime/ownership. */
  if (Args->hDevice == NULL && (flags & ADMISSION_DEVICE_SYSTEM) == 0u)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_RUNTIME_HANDLE,
                         STATUS_INVALID_PARAMETER);
  device = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*device),
                           ADMISSION_POOL_TAG);
  if (device == NULL)
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_POOL,
                         STATUS_INSUFFICIENT_RESOURCES);
  RtlZeroMemory(device, sizeof(*device));
  if (!AdmissionObjectsCreateDevice(&adapter->ObjectAdapter, Args->hDevice,
                                    flags, &device->Object)) {
    /* Every argument was checked above, so this is the count (or an adapter
     * that is stopping): never reported as a bad argument. */
    ExFreePoolWithTag(device, ADMISSION_POOL_TAG);
    CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_OBJECTS,
                         STATUS_INSUFFICIENT_RESOURCES);
  }
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  {
    NTSTATUS status = AdmissionGpuvaG3AttachDevice(
        adapter, device, Args->hKmdProcess);
    if (!NT_SUCCESS(status)) {
      (void)AdmissionObjectsDestroyDevice(&device->Object);
      ExFreePoolWithTag(device, ADMISSION_POOL_TAG);
      CREATE_DEVICE_REFUSE(ADMISSION_DEVICE_GATE_PROCESS, status);
    }
  }
#endif
  Args->hDevice = device;
  /* KMD-D1: a user-mode (non-system) device exists only after dxgkrnl finished
   * starting this adapter, i.e. after VidMm budgeted it: confirm once. */
  if ((flags & ADMISSION_DEVICE_SYSTEM) == 0u)
    AdmissionMemoryPoolRestartConfirm(adapter);
  AdmissionRecordDeviceGate(adapter, Args, ADMISSION_DEVICE_GATE_ADMITTED,
                            STATUS_SUCCESS);
#undef CREATE_DEVICE_REFUSE
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyDevice(HANDLE Device) {
  ADMISSION_DEVICE *device = (ADMISSION_DEVICE *)Device;
  if (device == NULL || !AdmissionObjectsDestroyDevice(&device->Object))
    return STATUS_DEVICE_BUSY;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionGpuvaG3DetachDevice(device);
#endif
  ExFreePoolWithTag(device, ADMISSION_POOL_TAG);
  return STATUS_SUCCESS;
}

static VOID AdmissionDwmRecordPresent(
    ADMISSION_CONTEXT *Adapter, HANDLE Context,
    const DXGKARG_PRESENT *Present, NTSTATUS Status) {
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_DWM_DDI_EVENT event;
  if (Adapter == NULL)
    return;
  RtlZeroMemory(&event, sizeof(event));
  event.Kind = Present == NULL ? AdmissionDwmDdiPresentOther :
      Present->Flags.Blt ? AdmissionDwmDdiPresentBlt :
      Present->Flags.Flip ? AdmissionDwmDdiPresentFlip :
      AdmissionDwmDdiPresentOther;
  event.Status = (ULONG)Status;
  event.Context = (ULONGLONG)(ULONG_PTR)Context;
  if (Present != NULL) {
    event.Flags = Present->Flags.Value;
    event.SourceCount = Present->NumSrcAllocations;
    event.DestinationCount = Present->NumDstAllocations;
  }
  AdmissionDwmDdiProbeRecordWindows(Adapter, &event);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  AdmissionDwmFrameRecordPresent(Adapter, Context, Status, FALSE);
#endif
#else
  UNREFERENCED_PARAMETER(Adapter);
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Present);
  UNREFERENCED_PARAMETER(Status);
#endif
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiPresent(
    HANDLE Context, DXGKARG_PRESENT *Present) {
  ADMISSION_DEVICE *device = NULL;
  ADMISSION_CONTEXT *adapter = NULL;
  ADMISSION_RENDER_CONTEXT *renderContext =
      (ADMISSION_RENDER_CONTEXT *)Context;
  ADMISSION_OPEN_ALLOCATION *source;
  const ADMISSION_ALLOCATION_DESCRIPTION *description;
  NTSTATUS status;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  ADMISSION_STANDARD_PRESENT_EVENT traceEvent;
  RtlZeroMemory(&traceEvent, sizeof(traceEvent));
  traceEvent.Kind = AdmissionStandardPresentEventPresent;
  traceEvent.Phase = AdmissionStandardPresentPhaseEntry;
  traceEvent.ContextToken = (ULONGLONG)(ULONG_PTR)Context;
  traceEvent.Irql = KeGetCurrentIrql();
  if (Present != NULL) {
    traceEvent.Flags = Present->Flags.Value;
    traceEvent.NumSrc = Present->NumSrcAllocations;
    traceEvent.NumDst = Present->NumDstAllocations;
  }
#endif

  if (renderContext != NULL &&
      renderContext->Object.Magic == ADMISSION_OBJECT_CONTEXT_MAGIC &&
      renderContext->Object.Device != NULL &&
      renderContext->Object.Device->Magic == ADMISSION_OBJECT_DEVICE_MAGIC)
    device = CONTAINING_RECORD(renderContext->Object.Device,
                               ADMISSION_DEVICE, Object);
  else if (Context != NULL &&
           ((ADMISSION_DEVICE *)Context)->Object.Magic ==
               ADMISSION_OBJECT_DEVICE_MAGIC)
    device = (ADMISSION_DEVICE *)Context;

  if (device != NULL && device->Object.Adapter != NULL &&
      device->Object.Adapter->Magic == ADMISSION_OBJECT_ADAPTER_MAGIC)
    adapter = CONTAINING_RECORD(device->Object.Adapter,
                                ADMISSION_CONTEXT, ObjectAdapter);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (adapter != NULL)
    AdmissionDwmFrameRecordPresent(adapter, Context, STATUS_PENDING, TRUE);
#endif
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
  if (adapter != NULL) {
    InterlockedIncrement((volatile LONG *)&adapter->BltProbe.PresentCalls);
    if (Present != NULL && Present->Flags.Value == 1u)
      InterlockedIncrement((volatile LONG *)&adapter->BltProbe.PresentBltCalls);
  }
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif

  if (adapter != NULL)
    AdmissionFlushPresentTransfer(adapter);
  if (adapter != NULL)
    AdmissionFlushGdiReceipt(adapter);
  /* MPO-REG-1: DxgkDdiPresent runs on DWM's present thread for every flip;
   * the periodic MPO receipt is written by the publish work item, never
   * here (it wrote 10 KB of registry here once a second). */
  if (adapter != NULL)
    AdmissionQueueMpoPublish(adapter);
  if (device != NULL && Present != NULL &&
      AdmissionPresentBltFlags(Present->Flags.Value)) {
    status = AdmissionPresentBlt(device, Context, Present);
    if (!NT_SUCCESS(status))
      AdmissionRecordPresent(device, Present, 4u, status);
    /* G2 HW3 receipt-only: the blts of GL and D3D processes. */
    if (renderContext->Object.Magic == ADMISSION_OBJECT_CONTEXT_MAGIC &&
        (renderContext->Object.Flags &
         (ADMISSION_CONTEXT_VIRTUAL_ADDRESSING | ADMISSION_CONTEXT_SYSTEM |
          ADMISSION_CONTEXT_GDI)) == ADMISSION_CONTEXT_VIRTUAL_ADDRESSING)
      AdmissionRecordG2PresentDdi(adapter, device, Context, Present, status);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    if (NT_SUCCESS(status) && Present->pAllocationList != NULL) {
      source = (ADMISSION_OPEN_ALLOCATION *)
          ((renderContext->Object.Magic == ADMISSION_OBJECT_CONTEXT_MAGIC &&
            (renderContext->Object.Flags & ADMISSION_CONTEXT_VIRTUAL_ADDRESSING) != 0u)
               ? Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX]
                     .hDeviceSpecificAllocation
               : Present->pAllocationList[DXGK_PRESENT_SOURCE_INDEX]
                     .hDeviceSpecificAllocation);
      if (source != NULL &&
          source->Magic == ADMISSION_OPEN_ALLOCATION_MAGIC &&
          source->Device == device && source->Allocation != NULL &&
          source->Allocation->Magic == ADMISSION_ALLOCATION_OBJECT_MAGIC)
        traceEvent.AllocationToken =
            (ULONGLONG)(ULONG_PTR)source->Allocation;
    }
    traceEvent.Phase = AdmissionStandardPresentPhaseExit;
    traceEvent.Status = (ULONG)status;
    AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
    AdmissionDwmRecordPresent(adapter, Context, Present, status);
    return status;
  }

  /* EXP956: dxgkrnl issues the FlipOnVSyncMmIo present with no allocation
   * list; there is no DMA to build and SetVidPnSourceAddress flips later. */
  /* PF-1 (EXP2355/2356): for an MPO present dxgkrnl first calls this DDI
   * with Flip | FlipWithNoWait | FlipWithMultiPlaneOverlay (0x100c) and
   * nothing else; the Set3 that follows performs the flip.  Refusing it made
   * the runtime mark DWM's device in error (ETW 467 reason 6) every cycle.
   * FlipWithMultiPlaneOverlay only while MPO is reported (DRIVERCAPS). */
  if (device != NULL && Present != NULL && Present->pDmaBuffer == NULL &&
      AdmissionMpoNoDmaFlipAccepted(
          Present->Flags.Value,
          adapter != NULL && AdmissionScanoutMpoEffective(adapter) ? 1u : 0u) &&
      Present->NumSrcAllocations == 0u && Present->NumDstAllocations == 0u &&
      Present->pPrivateDriverData == NULL &&
      Present->PrivateDriverDataSize == 0u) {
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    traceEvent.Phase = AdmissionStandardPresentPhaseExit;
    traceEvent.Status = (ULONG)STATUS_SUCCESS;
    AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
    AdmissionDwmRecordPresent(adapter, Context, Present, STATUS_SUCCESS);
    return STATUS_SUCCESS;
  }
  /* FlipOnVSyncMmIo flip: no DMA buffer; SetVidPnSourceAddress performs it.
   * dxgkrnl marks the legacy DWM flip FlipWithNoWait (0x8), which an MMIO
   * flip already satisfies because it never stalls the GPU pipeline. */
  if (device == NULL || Present == NULL || Present->pDmaBuffer != NULL ||
      (Present->Flags.Value & ~0x8u) != 0x4u ||
      Present->pAllocationInfo == NULL ||
      Present->NumSrcAllocations != 1u || Present->NumDstAllocations != 0u ||
      Present->pPrivateDriverData != NULL ||
      Present->PrivateDriverDataSize != 0u ||
      Present->pAllocationInfo[DXGK_PRESENT_DESTINATION_INDEX]
              .hDeviceSpecificAllocation != NULL) {
    AdmissionRecordPresent(device, Present, 1u, STATUS_INVALID_PARAMETER);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    traceEvent.Phase = AdmissionStandardPresentPhaseExit;
    traceEvent.Status = (ULONG)STATUS_INVALID_PARAMETER;
    AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
    AdmissionDwmRecordPresent(adapter, Context, Present,
                              STATUS_INVALID_PARAMETER);
    return STATUS_INVALID_PARAMETER;
  }
  source = (ADMISSION_OPEN_ALLOCATION *)
      Present->pAllocationInfo[DXGK_PRESENT_SOURCE_INDEX]
          .hDeviceSpecificAllocation;
  if (source == NULL || source->Magic != ADMISSION_OPEN_ALLOCATION_MAGIC ||
      source->Device != device || source->Allocation == NULL ||
      source->Allocation->Magic != ADMISSION_ALLOCATION_OBJECT_MAGIC) {
    AdmissionRecordPresent(device, Present, 2u, STATUS_INVALID_HANDLE);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    traceEvent.Phase = AdmissionStandardPresentPhaseExit;
    traceEvent.Status = (ULONG)STATUS_INVALID_HANDLE;
    AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
    AdmissionDwmRecordPresent(adapter, Context, Present,
                              STATUS_INVALID_HANDLE);
    return STATUS_INVALID_HANDLE;
  }
  description = &source->Allocation->Description;
  /* rc106: the flip source has the committed source-mode geometry.  rc110
   * (EXP2049): a linear scanout-capable allocation in any broker format,
   * not necessarily the committed source mode's pixel format. */
  if (!AdmissionAllocationDescriptionValid(description) ||
      adapter == NULL ||
      !((const ADMISSION_ALLOCATION_HANDLE *)source->Allocation)
           ->ScanoutCapable ||
      description->Width != adapter->CommittedWidth ||
      description->Height != adapter->CommittedHeight ||
      description->Pitch != adapter->CommittedStride ||
      description->BytesPerPixel != 4u ||
      description->Size != (ULONGLONG)adapter->CommittedStride *
                               adapter->CommittedHeight ||
      !AdmissionScanoutSourceModeSupported(adapter, adapter->CommittedWidth,
                                           adapter->CommittedHeight,
                                           adapter->CommittedStride) ||
      !AdmissionScanoutFormatSupported(adapter,
                                       (D3DDDIFORMAT)description->Format)) {
    AdmissionRecordPresent(device, Present, 3u,
                            STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
    traceEvent.Phase = AdmissionStandardPresentPhaseExit;
    traceEvent.Status =
        (ULONG)STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
    AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
    AdmissionDwmRecordPresent(adapter, Context, Present,
                              STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE);
    return STATUS_GRAPHICS_INVALID_VIDEO_PRESENT_SOURCE_MODE;
  }
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  traceEvent.Phase = AdmissionStandardPresentPhaseExit;
  traceEvent.Status = (ULONG)STATUS_SUCCESS;
  traceEvent.AllocationToken = (ULONGLONG)(ULONG_PTR)source->Allocation;
  AdmissionStandardPresentTraceRecordWindows(adapter, &traceEvent);
#endif
  AdmissionDwmRecordPresent(adapter, Context, Present, STATUS_SUCCESS);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiStopCapture(
    HANDLE Adapter, const DXGKARG_STOPCAPTURE *StopCapture) {
  UNUSED(Adapter);
  UNUSED(StopCapture);
  /* No capture engine or capture allocations exist, so nothing is active. */
  return STATUS_SUCCESS;
}

FAIL2(AdmissionDdiCreateOverlay, HANDLE, Adapter, DXGKARG_CREATEOVERLAY *, Args)
FAIL2(AdmissionDdiUpdateOverlay, HANDLE, Overlay, const DXGKARG_UPDATEOVERLAY *,
      Args)
FAIL2(AdmissionDdiFlipOverlay, HANDLE, Overlay, const DXGKARG_FLIPOVERLAY *,
      Args)

_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyOverlay(HANDLE Overlay) {
  UNUSED(Overlay);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiEscape(
    HANDLE Adapter, const DXGKARG_ESCAPE *Args) {
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (Args != NULL && Args->pPrivateDriverData != NULL &&
      Args->PrivateDriverDataSize >= sizeof(ULONG)) {
    ULONG private_magic;
    RtlCopyMemory(&private_magic, Args->pPrivateDriverData, sizeof(private_magic));
#ifdef APPLE_AGX_NATIVE_STAGING
    if (private_magic == ADMISSION_NATIVE_STAGING_MAGIC)
      return AdmissionGpuvaG3NativeStagingEscape((ADMISSION_CONTEXT *)Adapter, Args);
#endif
    if (private_magic == 0x33565041u)
      return AdmissionGpuvaG3PrivateEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == APPLE_AGX_G4_PREFLIGHT_MAGIC)
      return AdmissionGpuvaG4PreflightEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == APPLE_AGX_G3_NATIVE_QUERY_MAGIC)
      return AdmissionGpuvaG3NativeQueryEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC)
      return AdmissionGpuvaG3NativeQueryBatchEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == 0x43565041u)
      return AdmissionGpuvaG3CopyEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == ADMISSION_TDR_DRILL_MAGIC)
      return AdmissionPlatformTdrDrillEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == ADMISSION_FW_RESTART_DRILL_MAGIC)
      return AdmissionPlatformFwRestartDrillEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == ADMISSION_GPU_FAULT_DRILL_MAGIC)
      return AdmissionGpuvaG3FaultDrillEscape((ADMISSION_CONTEXT *)Adapter, Args);
    if (private_magic == ADMISSION_GPU_TIMESTAMP_QUERY_MAGIC)
      return AdmissionPlatformGpuTimestampEscape((ADMISSION_CONTEXT *)Adapter, Args);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    if (private_magic == ADMISSION_DWM_FRAME_ARM_MAGIC)
      return AdmissionGpuvaG3FrameArmEscape((ADMISSION_CONTEXT *)Adapter, Args);
#endif
  }
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_BLT_PROBE_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  ULONG magic;
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  ADMISSION_PRESENT_QUERY *query;
#endif
  if (context == NULL || !context->Started || Args == NULL ||
      Args->pPrivateDriverData == NULL || Args->PrivateDriverDataSize < sizeof(magic))
    return STATUS_INVALID_PARAMETER;
  magic = *(const ULONG *)Args->pPrivateDriverData;
  if (magic == APPLE_AGX_VSYNC_QUERY_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(APPLE_AGX_VSYNC_QUERY))
    return AdmissionScanoutQueryTimeline(
        context, (APPLE_AGX_VSYNC_QUERY *)Args->pPrivateDriverData);
#if defined(APPLE_AGX_BLT_PROBE_QUALIFICATION)
  if (magic == ADMISSION_BLT_PROBE_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(ADMISSION_BLT_PROBE))
    return AdmissionBltProbeQueryWindows(
        context, (ADMISSION_BLT_PROBE *)Args->pPrivateDriverData);
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION) || defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (magic == ADMISSION_DWM_DDI_PROBE_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(ADMISSION_DWM_DDI_PROBE))
    return AdmissionDwmDdiProbeQueryWindows(
        context, (ADMISSION_DWM_DDI_PROBE *)Args->pPrivateDriverData);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (magic == ADMISSION_DWM_FRAME_PROBE_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(ADMISSION_DWM_FRAME_PROBE))
    return AdmissionDwmFrameProbeQueryWindows(
        context, (ADMISSION_DWM_FRAME_PROBE *)Args->pPrivateDriverData);
#endif
#endif
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  if (magic == ADMISSION_STANDARD_PRESENT_TRACE_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(ADMISSION_STANDARD_PRESENT_TRACE))
    return AdmissionStandardPresentTraceQueryWindows(
        context, (ADMISSION_STANDARD_PRESENT_TRACE *)Args->pPrivateDriverData);
#endif
#if defined(APPLE_AGX_VISIBLE_AGX_QUALIFICATION)
  if (magic == ADMISSION_RETIREMENT_QUERY_MAGIC &&
      Args->PrivateDriverDataSize == sizeof(ADMISSION_RETIREMENT_QUERY))
    return AdmissionScanoutRetireQualification(
        context, (ADMISSION_RETIREMENT_QUERY *)Args->pPrivateDriverData);
  if (magic != ADMISSION_PRESENT_QUERY_MAGIC ||
      Args->PrivateDriverDataSize != sizeof(*query))
    return STATUS_INVALID_PARAMETER;
  query = (ADMISSION_PRESENT_QUERY *)Args->pPrivateDriverData;
  return AdmissionScanoutQueryQualification(context, query);
#else
  return STATUS_INVALID_PARAMETER;
#endif
#else
  UNREFERENCED_PARAMETER(Adapter);
  UNREFERENCED_PARAMETER(Args);
  return STATUS_NOT_SUPPORTED;
#endif
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiCreateContext(
    HANDLE Device, DXGKARG_CREATECONTEXT *Args) {
  ADMISSION_DEVICE *device = (ADMISSION_DEVICE *)Device;
  ADMISSION_CONTEXT *adapter;
  ADMISSION_RENDER_CONTEXT *context;
  ADMISSION_WIN32_CONTEXT_CREATE win32Create;
  KIRQL oldIrql;
  ULONG flags;
  APPLE_AGX_U32 win32Generation = 0u;
  APPLE_AGX_BOOL win32Transport = APPLE_AGX_FALSE;
  const VOID *privateData = NULL;
  APPLE_AGX_BOOL legacyQualification = APPLE_AGX_FALSE;
  APPLE_AGX_BOOL systemOrGdi;
  ADMISSION_WIN32_TRANSPORT_RESULT win32Result;
  BOOLEAN generationClaimed = FALSE;
  LONG previousGeneration;

  if (device == NULL ||
      device->Object.Magic != ADMISSION_OBJECT_DEVICE_MAGIC ||
      device->Object.Adapter == NULL || Args == NULL)
    return STATUS_INVALID_PARAMETER;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  adapter = CONTAINING_RECORD(device->Object.Adapter, ADMISSION_CONTEXT,
                              ObjectAdapter);
  AdmissionRecordGpuvaG3ContextInput(adapter->PhysicalDeviceObject, Args,
                                      KeGetCurrentIrql());
#endif
  flags = Args->Flags.Value;
  if ((flags & ~ADMISSION_CONTEXT_VALID_FLAGS) != 0u)
    return STATUS_NOT_SUPPORTED;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  /* B23 (D1a): a user context without VirtualAddressing would get a
   * patch-list context outside its process graph. Refused (fail closed);
   * the input receipt above records the flags. */
  if (!AdmissionObjectsG3ContextAllowed(flags))
    return STATUS_NOT_SUPPORTED;
#endif
  systemOrGdi = ((flags & ADMISSION_CONTEXT_SYSTEM) != 0u ||
                 Args->Flags.GdiContext || Args->Flags.TestContext)
                    ? APPLE_AGX_TRUE
                    : APPLE_AGX_FALSE;
#if defined(APPLE_AGX_SUBMIT_QUALIFICATION)
  legacyQualification = APPLE_AGX_TRUE;
#endif
  if (Args->pPrivateDriverData != NULL &&
      Args->PrivateDriverDataSize == sizeof(win32Create)) {
    __try {
      RtlCopyMemory(&win32Create, Args->pPrivateDriverData,
                    sizeof(win32Create));
      privateData = &win32Create;
    }
    __except(EXCEPTION_EXECUTE_HANDLER) {
      return STATUS_INVALID_USER_BUFFER;
    }
  }
  win32Result = AdmissionWin32ContextCreateValidate(
      privateData, Args->PrivateDriverDataSize, systemOrGdi,
      legacyQualification, &win32Generation, &win32Transport);
  if (win32Result != AdmissionWin32TransportSuccess)
    return STATUS_INVALID_PARAMETER;
  /* VidSch also supplies no runtime handle for its paging SystemContext. */
  if (Args->hContext == NULL && (flags & ADMISSION_CONTEXT_SYSTEM) == 0u)
    return STATUS_INVALID_PARAMETER;
  if (win32Transport) {
    previousGeneration = InterlockedCompareExchange(
        &device->Win32Generation, (LONG)win32Generation, 0);
    if (previousGeneration != 0 &&
        (ULONG)previousGeneration != win32Generation)
      return STATUS_INVALID_PARAMETER;
    generationClaimed = previousGeneration == 0 ? TRUE : FALSE;
  }
  context = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*context),
                            ADMISSION_POOL_TAG);
  if (context == NULL) {
    if (generationClaimed)
      (void)InterlockedCompareExchange(
          &device->Win32Generation, 0, (LONG)win32Generation);
    return STATUS_INSUFFICIENT_RESOURCES;
  }
  RtlZeroMemory(context, sizeof(*context));
  context->Win32Generation = win32Generation;
  context->Win32Transport = win32Transport ? TRUE : FALSE;
  AppleAgxSchedulerContextInitialize(&context->SchedulerContext);
  AdmissionPrepatchedInitialize(&context->PrepatchedRender);
  if (!AdmissionObjectsCreateContext(
          &device->Object, Args->hContext, Args->NodeOrdinal,
          Args->EngineAffinity, flags, &context->Object)) {
    if (generationClaimed)
      (void)InterlockedCompareExchange(
          &device->Win32Generation, 0, (LONG)win32Generation);
    ExFreePoolWithTag(context, ADMISSION_POOL_TAG);
    return STATUS_INVALID_PARAMETER;
  }
  adapter = CONTAINING_RECORD(device->Object.Adapter, ADMISSION_CONTEXT,
                              ObjectAdapter);
  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  if (!AppleAgxSchedulerCreateContext(
          Args->NodeOrdinal ? &adapter->PagingScheduler : &adapter->Scheduler,
          &context->SchedulerContext, 0u, Args->EngineAffinity)) {
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
    (void)AdmissionObjectsDestroyContext(&context->Object);
    if (generationClaimed)
      (void)InterlockedCompareExchange(
          &device->Win32Generation, 0, (LONG)win32Generation);
    ExFreePoolWithTag(context, ADMISSION_POOL_TAG);
    return STATUS_INVALID_DEVICE_STATE;
  }
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  {
    NTSTATUS status = AdmissionGpuvaG3AttachContext(context, device);
    if (!NT_SUCCESS(status)) {
      KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
      (void)AppleAgxSchedulerDestroyContext(
          context->Object.NodeOrdinal ? &adapter->PagingScheduler : &adapter->Scheduler,
          &context->SchedulerContext);
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      (void)AdmissionObjectsDestroyContext(&context->Object);
      ExFreePoolWithTag(context, ADMISSION_POOL_TAG);
      return status;
    }
    /* G2 HW2b: a process that submits GPU work presents; its present
     * arena is made here, before this context submits anything. */
    if (Args->Flags.VirtualAddressing && !systemOrGdi)
      (void)AdmissionGpuvaG3EnsurePresentArena(context);
    if (Args->Flags.VirtualAddressing && Args->Flags.GdiContext &&
        adapter->GdiAccel != 0u)
      (void)AdmissionGpuvaG3EnsureGdiArena(context);
  }
#endif

  RtlZeroMemory(&Args->ContextInfo, sizeof(Args->ContextInfo));
  Args->ContextInfo.PagingCompanionNodeId = adapter->LiveAdditivePaging;
  Args->ContextInfo.DmaBufferSize = ADMISSION_DMA_BUFFER_SIZE;
  Args->ContextInfo.DmaBufferSegmentSet = Args->Flags.VirtualAddressing
      ? (1u << (ADMISSION_MEMORY_APERTURE_SEGMENT - 1u))
      : 0u;
  Args->ContextInfo.DmaBufferPrivateDataSize =
      ADMISSION_GDI_DMA_PRIVATE_SIZE;
  if (Args->Flags.VirtualAddressing && !systemOrGdi) {
    /* WDDM GPUVA packet scheduling retains only written-primary references. */
    Args->ContextInfo.Caps.NoPatchingRequired = 1u;
    Args->ContextInfo.AllocationListSize = 16u;
    Args->ContextInfo.PatchLocationListSize = 0u;
  } else if (Args->Flags.GdiContext) {
    Args->ContextInfo.AllocationListSize =
        ADMISSION_GDI_ALLOCATION_LIST_SIZE;
    Args->ContextInfo.PatchLocationListSize =
        ADMISSION_GDI_PATCH_LIST_SIZE;
  } else {
    Args->ContextInfo.AllocationListSize = ADMISSION_ALLOCATION_LIST_SIZE;
    Args->ContextInfo.PatchLocationListSize = ADMISSION_PATCH_LIST_SIZE;
  }
  Args->hContext = context;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionRecordGpuvaG3DmaContext(adapter->PhysicalDeviceObject, Args);
#endif
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyContext(HANDLE Context) {
  ADMISSION_RENDER_CONTEXT *context = (ADMISSION_RENDER_CONTEXT *)Context;
  ADMISSION_CONTEXT *adapter;
  KIRQL oldIrql;
  if (context == NULL ||
      context->Object.Magic != ADMISSION_OBJECT_CONTEXT_MAGIC ||
      context->Object.Device == NULL || context->Object.Device->Adapter == NULL ||
      context->Object.FenceOutstanding != 0u ||
      AdmissionPrepatchedActive(&context->PrepatchedRender))
    return STATUS_DEVICE_BUSY;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (AdmissionGdiCpuHoldsContext(
          CONTAINING_RECORD(context->Object.Device->Adapter,
                            ADMISSION_CONTEXT, ObjectAdapter), context))
    return STATUS_DEVICE_BUSY;
  if (!AdmissionGpuvaG3PrivateRetireContext(context)) return STATUS_DEVICE_BUSY;
#endif
  adapter = CONTAINING_RECORD(context->Object.Device->Adapter,
                              ADMISSION_CONTEXT, ObjectAdapter);
  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  if (context->Object.FenceOutstanding != 0u) {
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
    return STATUS_DEVICE_BUSY;
  }
  if (!AppleAgxSchedulerDestroyContext(
          context->Object.NodeOrdinal ? &adapter->PagingScheduler : &adapter->Scheduler,
          &context->SchedulerContext)) {
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
    return STATUS_DEVICE_BUSY;
  }
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
  if (!AdmissionObjectsDestroyContext(&context->Object))
    return STATUS_DEVICE_BUSY;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionGpuvaG3DetachContext(context);
#endif
  ExFreePoolWithTag(context, ADMISSION_POOL_TAG);
  return STATUS_SUCCESS;
}


_Use_decl_annotations_ NTSTATUS AdmissionDdiSetPowerComponentFState(
    PVOID MiniportDeviceContext, UINT ComponentIndex, UINT FState) {
  UNUSED(MiniportDeviceContext);
  UNUSED(ComponentIndex);
  UNUSED(FState);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiPowerRuntimeControlRequest(
    PVOID MiniportDeviceContext, LPCGUID PowerControlCode, PVOID InBuffer,
    SIZE_T InBufferSize, PVOID OutBuffer, SIZE_T OutBufferSize,
    PSIZE_T BytesReturned) {
  UNUSED(MiniportDeviceContext);
  UNUSED(PowerControlCode);
  UNUSED(InBuffer);
  UNUSED(InBufferSize);
  UNUSED(OutBuffer);
  UNUSED(OutBufferSize);
  if (BytesReturned != NULL)
    *BytesReturned = 0;
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AdmissionDdiGetNodeMetadata(
    HANDLE Adapter, UINT NodeOrdinal, DXGKARG_GETNODEMETADATA *NodeMetadata) {
  ADMISSION_CONTEXT *context = (ADMISSION_CONTEXT *)Adapter;
  NTSTATUS status;

  if (context == NULL || NodeMetadata == NULL)
    return STATUS_INVALID_PARAMETER;
  if (NodeOrdinal > context->LiveAdditivePaging)
    return STATUS_INVALID_PARAMETER;

  RtlZeroMemory(NodeMetadata, sizeof(*NodeMetadata));
  NodeMetadata->EngineType = NodeOrdinal ? DXGK_ENGINE_TYPE_COPY : DXGK_ENGINE_TYPE_3D;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  if (context->GpuvaG3State != NULL) {
    APPLE_AGX_GPUVA_G3_ADMISSION_CONTRACT model =
        AppleAgxGpuvaG3AdmissionContract(1u,
                                         ADMISSION_GPUVA_G1B_PAGE_PROFILE);
    if (!AdmissionGpuvaG3DeclarationReady(context))
      return STATUS_INVALID_DEVICE_STATE;
    NodeMetadata->GpuMmuSupported = NodeOrdinal ? 1u :
        (model.NodeGpuMmuMask & (1u << NodeOrdinal)) != 0u;
    NodeMetadata->IoMmuSupported =
        (model.NodeIoMmuMask & (1u << NodeOrdinal)) != 0u;
  }
#endif
  status = RtlStringCchCopyW(NodeMetadata->FriendlyName,
                             RTL_NUMBER_OF(NodeMetadata->FriendlyName),
                             NodeOrdinal ? L"Apple AGX CPU paging" : L"Apple AGX 3D node");
  AdmissionRecordDevice(context->PhysicalDeviceObject,
                        AdmissionReceiptNodeMetadata, status);
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionRecordGpuvaG3Node(context->PhysicalDeviceObject, NodeOrdinal,
                             NodeMetadata, status);
#endif
  if (!NT_SUCCESS(status))
    return status;
  return STATUS_SUCCESS;
}

#if !defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
FAIL2(AdmissionDdiSubmitCommandVirtual, HANDLE, Adapter,
      const DXGKARG_SUBMITCOMMANDVIRTUAL *, Args)
FAIL2(AdmissionDdiCreateProcess, PVOID, MiniportDeviceContext,
      DXGKARG_CREATEPROCESS *, Args)

_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyProcess(
    PVOID MiniportDeviceContext, HANDLE KmdProcessHandle) {
  UNUSED(MiniportDeviceContext);
  UNUSED(KmdProcessHandle);
  return STATUS_SUCCESS;
}
#endif

/* C11d: the one node's clock (D3D12 GetTimestampFrequency and
 * GetClockCalibration; EXP1373 returned E_NOTIMPL without it) */
_Use_decl_annotations_ NTSTATUS AdmissionDdiCalibrateGpuClock(
    HANDLE Adapter, UINT32 NodeOrdinal, UINT32 EngineOrdinal,
    DXGKARG_CALIBRATEGPUCLOCK *ClockCalibration) {
  if (NodeOrdinal != 0u || EngineOrdinal != 0u) return STATUS_INVALID_PARAMETER;
  return AdmissionPlatformCalibrateGpuClock((ADMISSION_CONTEXT *)Adapter,
                                            ClockCalibration);
}

_Use_decl_annotations_ VOID AdmissionDdiSetStablePowerState(
    HANDLE Adapter, const DXGKARG_SETSTABLEPOWERSTATE *StablePowerState) {
  UNUSED(Adapter);
  UNUSED(StablePowerState);
}

#undef FAIL2
#undef UNUSED
