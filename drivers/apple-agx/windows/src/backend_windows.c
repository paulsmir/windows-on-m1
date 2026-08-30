#include "apple_agx_driver.h"

static NTSTATUS AppleAgxBackendResultToStatus(
    APPLE_AGX_BACKEND_RUNTIME_RESULT Result) {
  if (Result == AppleAgxBackendRuntimeResultOk)
    return STATUS_SUCCESS;
  if (Result == AppleAgxBackendRuntimeResultInvalidArgument)
    return STATUS_INVALID_PARAMETER;
  if (Result == AppleAgxBackendRuntimeResultInvalidState ||
      Result == AppleAgxBackendRuntimeResultBusy)
    return STATUS_INVALID_DEVICE_STATE;
  if (Result == AppleAgxBackendRuntimeResultMemoryFailed)
    return STATUS_INSUFFICIENT_RESOURCES;
  return STATUS_DEVICE_HARDWARE_ERROR;
}

static BOOLEAN AppleAgxWindowsBackendSharedPoolMappingValid(
    const APPLE_AGX_ADAPTER *Adapter, const APPLE_AGX_MEMORY_OBJECT *Pool) {
  const APPLE_AGX_UAT_INVENTORY *inventory;
  ULONG index;
  if (Adapter == NULL || Pool == NULL ||
      Pool != &Adapter->GdiMemoryPool.Object || !Adapter->GdiMemoryReady ||
      !Adapter->RenderResidency.Initialized ||
      Pool->Context != Adapter->RenderResidency.Context ||
      Pool->GpuVirtualAddress != APPLE_AGX_BACKEND_BRIDGE_GDI_GPU_BASE ||
      !AppleAgxWindowsMemoryObjectIsNonCached(Pool))
    return FALSE;
  inventory = &Adapter->RenderResidency.Inventory;
  if (inventory->Mappings == NULL ||
      inventory->MappingCount > inventory->MappingCapacity)
    return FALSE;
  for (index = 0u; index < inventory->MappingCount; ++index) {
    const APPLE_AGX_UAT_MAPPING *mapping = &inventory->Mappings[index];
    if (mapping->Context == Pool->Context &&
        mapping->VirtualAddress == Pool->GpuVirtualAddress &&
        mapping->PhysicalAddress == Pool->DeviceAddress &&
        mapping->Length == Pool->Length &&
        mapping->Protection == AppleAgxUatGpuSharedReadWrite &&
        mapping->PhysicalStride == J313_AGX_G2_PAGE_SIZE)
      return TRUE;
  }
  return FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendSynchronizeSharedMemory(
    void *Context, const APPLE_AGX_MEMORY_OBJECT *Pool, const void *Address,
    APPLE_AGX_BACKEND_U32 Bytes,
    APPLE_AGX_BACKEND_MEMORY_SYNC_DIRECTION Direction) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  if (adapter == NULL || Pool == NULL || Address != Pool->CpuAddress ||
      Bytes != Pool->Length ||
      (Direction != AppleAgxBackendMemorySyncForDevice &&
       Direction != AppleAgxBackendMemorySyncForCpu) ||
      !AppleAgxWindowsBackendSharedPoolMappingValid(adapter, Pool))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBackendMemorySyncInitialize(
    APPLE_AGX_ADAPTER *Adapter, APPLE_AGX_BACKEND_MEMORY_SYNC_IO *Io) {
  if (Adapter == NULL || Io == NULL || !Adapter->GdiMemoryReady ||
      !AppleAgxWindowsBackendSharedPoolMappingValid(
          Adapter, &Adapter->GdiMemoryPool.Object))
    return STATUS_INVALID_DEVICE_STATE;
  RtlZeroMemory(Io, sizeof(*Io));
  Io->Context = Adapter;
  Io->Synchronize = AppleAgxWindowsBackendSynchronizeSharedMemory;
  return STATUS_SUCCESS;
}

#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendMap(
    void *Context, void **CpuAddress, APPLE_AGX_BACKEND_U64 *GpuAddress,
    APPLE_AGX_BACKEND_U32 *Bytes) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 AppleAgxBackendMemoryBridgeBorrow(
                     &adapter->BackendMemory, CpuAddress, GpuAddress, Bytes)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendUnmap(
    void *Context, void *CpuAddress, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 AppleAgxBackendMemoryBridgeRelease(
                     &adapter->BackendMemory, CpuAddress, Bytes)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendResolve(
    void *Context, const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    const unsigned char **Bytes, APPLE_AGX_BACKEND_U32 *ByteCount) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && Submission != NULL &&
                 AppleAgxBackendMemoryBridgeResolve(
                     &adapter->BackendMemory, Submission->PrivateData,
                     Submission->PrivateDataBytes, Submission->PrivateDataStart,
                     Submission->PrivateDataEnd,
                     Submission->DmaSubmissionStart,
                     Submission->DmaSubmissionEnd, Bytes, ByteCount)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendFlushForDevice(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 AppleAgxBackendMemoryBridgeFlushForDevice(
                     &adapter->BackendMemory, Address, Bytes)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendFlushForCpu(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 AppleAgxBackendMemoryBridgeFlushForCpu(
                     &adapter->BackendMemory, Address, Bytes)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendAcquirePrepared(
    void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
    APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  if (adapter == NULL || Arena == NULL || Roots == NULL ||
      !adapter->BackendMemory.Borrowed ||
      adapter->BackendMemory.Pool == NULL ||
      Arena != adapter->BackendMemory.Pool->CpuAddress ||
      ArenaBytes != APPLE_AGX_BACKEND_BRIDGE_GDI_POOL_BYTES ||
      !AppleAgxBackendMemoryBridgeRootsValid(&adapter->BackendMemory.Roots))
    return APPLE_AGX_BACKEND_FALSE;
  *Roots = adapter->BackendMemory.Roots;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendRelocate(
    void *Context, void *Arena, APPLE_AGX_BACKEND_U32 ArenaBytes,
    const APPLE_AGX_RENDER_TEMPLATE_ROOTS *Roots,
    const unsigned char *SubmissionBytes,
    APPLE_AGX_BACKEND_U32 SubmissionByteCount,
    const APPLE_AGX_BACKEND_SUBMISSION *Submission,
    APPLE_AGX_BACKEND_JOB_IMAGE *Job) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Image.Relocate != NULL
             ? adapter->BackendPlatformIo.Image.Relocate(
                   adapter->BackendPlatformIo.Context, Arena, ArenaBytes,
                   Roots, SubmissionBytes, SubmissionByteCount, Submission,
                   Job)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendPublish(void *Context) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 adapter->BackendPlatformIo.RenderContext.Publish != NULL
             ? adapter->BackendPlatformIo.RenderContext.Publish(
                   adapter->BackendPlatformIo.Context)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendUnpublish(void *Context) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL &&
                 adapter->BackendPlatformIo.RenderContext.Unpublish != NULL
             ? adapter->BackendPlatformIo.RenderContext.Unpublish(
                   adapter->BackendPlatformIo.Context)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendQueuesCreate(
    void *Context) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Queues.Create != NULL
             ? adapter->BackendPlatformIo.Queues.Create(
                   adapter->BackendPlatformIo.Context)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendQueuesDestroy(
    void *Context) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Queues.Destroy != NULL
             ? adapter->BackendPlatformIo.Queues.Destroy(
                   adapter->BackendPlatformIo.Context)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendRun3d(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Queues.Run3d != NULL
             ? adapter->BackendPlatformIo.Queues.Run3d(
                   adapter->BackendPlatformIo.Context, Job, Fence)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendRunTa(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  if (adapter == NULL || adapter->BackendPlatformIo.Queues.RunTa == NULL ||
      !adapter->BackendPlatformIo.Queues.RunTa(
          adapter->BackendPlatformIo.Context, Job, Fence))
    return APPLE_AGX_BACKEND_FALSE;
  if (AppleAgxBackendMemoryBridgeMarkSubmitted(&adapter->BackendMemory,
                                                Fence))
    return APPLE_AGX_BACKEND_TRUE;
  /* Runtime owns the single Stop receipt and preserves the exact fence. */
  return APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendQueuesStop(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Queues.Stop != NULL
             ? adapter->BackendPlatformIo.Queues.Stop(
                   adapter->BackendPlatformIo.Context, Fence)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendQueuesReset(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  return adapter != NULL && adapter->BackendPlatformIo.Queues.Reset != NULL
             ? adapter->BackendPlatformIo.Queues.Reset(
                   adapter->BackendPlatformIo.Context, Fence)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendComplete(
    void *Context, APPLE_AGX_BACKEND_U32 SubmissionFence,
    APPLE_AGX_BACKEND_U32 NodeOrdinal, APPLE_AGX_BACKEND_U32 EngineOrdinal,
    APPLE_AGX_BACKEND_COMPLETION_STATUS Status) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Context;
  if (adapter == NULL)
    return APPLE_AGX_BACKEND_FALSE;
  return AppleAgxBackendCompleteWindows(adapter, SubmissionFence, NodeOrdinal,
                                        EngineOrdinal, Status)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendRetire(
    void *Context, APPLE_AGX_BACKEND_U32 SubmissionFence,
    APPLE_AGX_BACKEND_U32 NodeOrdinal, APPLE_AGX_BACKEND_U32 EngineOrdinal) {
  return AppleAgxBackendRetireWindows(Context, SubmissionFence, NodeOrdinal,
                                      EngineOrdinal)
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendPlatformIoValid(
    const APPLE_AGX_BACKEND_IO *Io) {
  return Io != NULL && Io->Firmware.NowMs != NULL &&
         Io->Firmware.PowerOn != NULL &&
         Io->Firmware.CreateFirmwareUat != NULL &&
         Io->Firmware.BootAsc != NULL &&
         Io->Firmware.StartEndpoint != NULL &&
         Io->Firmware.PublishInitdata != NULL &&
         Io->Firmware.SendInitdata != NULL &&
         Io->Firmware.SendDeviceControlInit != NULL &&
         Io->Firmware.UpdateIdleTimestamp != NULL &&
         Io->Firmware.UnpublishInitdata != NULL &&
         Io->Firmware.StopEndpoint != NULL && Io->Firmware.StopAsc != NULL &&
         Io->Firmware.DestroyFirmwareUat != NULL &&
         Io->Firmware.PowerOff != NULL && Io->Image.Relocate != NULL &&
         Io->RenderContext.Publish != NULL &&
         Io->RenderContext.Unpublish != NULL &&
         Io->Queues.Create != NULL && Io->Queues.Destroy != NULL &&
         Io->Queues.Run3d != NULL && Io->Queues.RunTa != NULL &&
         Io->Queues.Stop != NULL && Io->Queues.Reset != NULL;
}

static void AppleAgxWindowsBackendInstallIo(
    APPLE_AGX_ADAPTER *Adapter) {
  Adapter->BackendIo.Firmware = Adapter->BackendPlatformIo.Firmware;
  Adapter->BackendIo.Context = Adapter;
  Adapter->BackendIo.Memory.Map = AppleAgxWindowsBackendMap;
  Adapter->BackendIo.Memory.Unmap = AppleAgxWindowsBackendUnmap;
  Adapter->BackendIo.Memory.Resolve = AppleAgxWindowsBackendResolve;
  Adapter->BackendIo.Memory.FlushForDevice =
      AppleAgxWindowsBackendFlushForDevice;
  Adapter->BackendIo.Memory.FlushForCpu = AppleAgxWindowsBackendFlushForCpu;
  Adapter->BackendIo.Image.AcquirePrepared =
      AppleAgxWindowsBackendAcquirePrepared;
  Adapter->BackendIo.Image.Relocate = AppleAgxWindowsBackendRelocate;
  Adapter->BackendIo.RenderContext.Publish = AppleAgxWindowsBackendPublish;
  Adapter->BackendIo.RenderContext.Unpublish = AppleAgxWindowsBackendUnpublish;
  Adapter->BackendIo.Queues.Create = AppleAgxWindowsBackendQueuesCreate;
  Adapter->BackendIo.Queues.Destroy = AppleAgxWindowsBackendQueuesDestroy;
  Adapter->BackendIo.Queues.Run3d = AppleAgxWindowsBackendRun3d;
  Adapter->BackendIo.Queues.RunTa = AppleAgxWindowsBackendRunTa;
  Adapter->BackendIo.Queues.Stop = AppleAgxWindowsBackendQueuesStop;
  Adapter->BackendIo.Queues.Reset = AppleAgxWindowsBackendQueuesReset;
  Adapter->BackendIo.Complete = AppleAgxWindowsBackendComplete;
  Adapter->BackendIo.Retire = AppleAgxWindowsBackendRetire;
}
#endif

_Use_decl_annotations_ NTSTATUS
AppleAgxWindowsBackendStart(APPLE_AGX_ADAPTER *Adapter) {
  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (Adapter->BackendRuntimeStarted ||
      Adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeStopped)
    return STATUS_INVALID_DEVICE_STATE;

#if !defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
  /*
   * Memory is ready, but firmware, render-context, queue publication and
   * completion ownership are not Windows platform primitives yet.  Admitting
   * the adapter here would make every later callback a false capability.
   */
  return STATUS_NOT_SUPPORTED;
#else
  APPLE_AGX_BACKEND_RUNTIME_RESULT result;
  NTSTATUS status;

  RtlZeroMemory(&Adapter->BackendPlatformIo,
                sizeof(Adapter->BackendPlatformIo));
  RtlZeroMemory(&Adapter->BackendIo, sizeof(Adapter->BackendIo));
  status = AppleAgxWindowsBackendPopulatePlatformIo(
      Adapter, &Adapter->BackendPlatformIo);
  if (!NT_SUCCESS(status))
    return status;
  if (!AppleAgxWindowsBackendPlatformIoValid(&Adapter->BackendPlatformIo)) {
    (void)AppleAgxWindowsBackendReleasePlatformIo(Adapter);
    return STATUS_NOT_SUPPORTED;
  }

  /* The Windows adapter, not the provider, owns these lifetime callbacks. */
  AppleAgxWindowsBackendInstallIo(Adapter);
  result = AppleAgxBackendRuntimeStart(&Adapter->BackendRuntime,
                                       &Adapter->BackendIo);
  if (result != AppleAgxBackendRuntimeResultOk) {
    Adapter->BackendRuntimeStarted =
        Adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeStopped;
    if (!Adapter->BackendRuntimeStarted)
      (void)AppleAgxWindowsBackendReleasePlatformIo(Adapter);
    return AppleAgxBackendResultToStatus(result);
  }
  Adapter->BackendRuntimeStarted = TRUE;
  return STATUS_SUCCESS;
#endif
}

_Use_decl_annotations_ NTSTATUS
AppleAgxWindowsBackendStop(APPLE_AGX_ADAPTER *Adapter) {
  APPLE_AGX_BACKEND_RUNTIME_RESULT result;

  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (!Adapter->BackendRuntimeStarted &&
      Adapter->BackendRuntime.Phase == AppleAgxBackendRuntimeStopped)
    return STATUS_SUCCESS;
  if (!Adapter->BackendRuntimeStarted)
    return STATUS_INVALID_DEVICE_STATE;

  result = AppleAgxBackendRuntimeStop(&Adapter->BackendRuntime);
  if (result != AppleAgxBackendRuntimeResultOk)
    return AppleAgxBackendResultToStatus(result);
  Adapter->BackendRuntimeStarted = FALSE;
#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
  {
    NTSTATUS release_status = AppleAgxWindowsBackendReleasePlatformIo(Adapter);
    if (!NT_SUCCESS(release_status))
      return release_status;
  }
#endif
  RtlZeroMemory(&Adapter->BackendIo, sizeof(Adapter->BackendIo));
  RtlZeroMemory(&Adapter->BackendPlatformIo,
                sizeof(Adapter->BackendPlatformIo));
  return STATUS_SUCCESS;
}
