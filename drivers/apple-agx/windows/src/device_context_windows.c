#include "apple_agx_driver.h"

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
_Use_decl_annotations_ BOOLEAN AppleAgxOneShotTokenValid(
    const VOID *Token, UINT TokenBytes, UINT NodeOrdinal,
    UINT EngineAffinity) {
  APPLE_AGX_ONE_SHOT_CONTEXT_TOKEN value;
  UINT index;

  if (Token == NULL ||
      TokenBytes != sizeof(APPLE_AGX_ONE_SHOT_CONTEXT_TOKEN))
    return FALSE;
  RtlCopyMemory(&value, Token, sizeof(value));
  if (value.Magic != APPLE_AGX_ONE_SHOT_TOKEN_MAGIC ||
      value.Version != APPLE_AGX_ONE_SHOT_TOKEN_VERSION ||
      value.Size != sizeof(value) ||
      value.ExperimentId != APPLE_AGX_ONE_SHOT_EXPERIMENT_ID ||
      value.NonceLow != APPLE_AGX_ONE_SHOT_NONCE_LOW ||
      value.NonceHigh != APPLE_AGX_ONE_SHOT_NONCE_HIGH ||
      value.NodeOrdinal != APPLE_AGX_ONE_SHOT_NODE_ORDINAL ||
      value.EngineAffinity != APPLE_AGX_ONE_SHOT_ENGINE_AFFINITY ||
      NodeOrdinal != value.NodeOrdinal ||
      EngineAffinity != value.EngineAffinity)
    return FALSE;
  for (index = 0u; index < RTL_NUMBER_OF(value.Reserved); ++index) {
    if (value.Reserved[index] != 0u)
      return FALSE;
  }
  return TRUE;
}
#endif

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCreateDevice(
    HANDLE Adapter, DXGKARG_CREATEDEVICE *CreateDevice) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  APPLE_AGX_DEVICE *device;

  if (adapter == NULL || CreateDevice == NULL)
    return STATUS_INVALID_PARAMETER;
  device = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*device),
                           APPLE_AGX_POOL_TAG);
  if (device == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;

  RtlZeroMemory(device, sizeof(*device));
  device->Magic = APPLE_AGX_DEVICE_MAGIC;
  device->Adapter = adapter;
  device->RuntimeDevice = CreateDevice->hDevice;
  device->Flags = CreateDevice->Flags;
  CreateDevice->hDevice = device;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiDestroyDevice(HANDLE Device) {
  APPLE_AGX_DEVICE *device = (APPLE_AGX_DEVICE *)Device;

  if (device == NULL || device->Magic != APPLE_AGX_DEVICE_MAGIC)
    return STATUS_INVALID_PARAMETER;
  if (device->ContextCount != 0 ||
      InterlockedCompareExchange(&device->AllocationCount, 0, 0) != 0)
    return STATUS_DEVICE_BUSY;
  device->Magic = 0;
  ExFreePoolWithTag(device, APPLE_AGX_POOL_TAG);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiOpenAllocation(
    HANDLE Device, const DXGKARG_OPENALLOCATION *OpenAllocation) {
  APPLE_AGX_DEVICE *device = (APPLE_AGX_DEVICE *)Device;
  DXGKARG_OPENALLOCATION *mutableOpenAllocation =
      (DXGKARG_OPENALLOCATION *)OpenAllocation;
  UINT index;

  if (device == NULL || device->Magic != APPLE_AGX_DEVICE_MAGIC ||
      OpenAllocation == NULL || OpenAllocation->NumAllocations == 0 ||
      OpenAllocation->pOpenAllocation == NULL ||
      OpenAllocation->pPrivateDriverData != NULL ||
      OpenAllocation->PrivateDriverSize != 0)
    return STATUS_INVALID_PARAMETER;

  for (index = 0; index < OpenAllocation->NumAllocations; ++index) {
    DXGK_OPENALLOCATIONINFO *info = &OpenAllocation->pOpenAllocation[index];
    const APPLE_AGX_GDI_ALLOCATION_PRIVATE *description;
    APPLE_AGX_OPEN_ALLOCATION *opened;

    if (info->hDeviceSpecificAllocation != NULL ||
        info->pPrivateDriverData == NULL ||
        info->PrivateDriverDataSize !=
            sizeof(APPLE_AGX_GDI_ALLOCATION_PRIVATE))
      goto Rollback;
    description = (const APPLE_AGX_GDI_ALLOCATION_PRIVATE *)
        info->pPrivateDriverData;
    if (!AppleAgxGdiAllocationDescriptionValid(description))
      goto Rollback;
    opened = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*opened),
                             APPLE_AGX_POOL_TAG);
    if (opened == NULL)
      goto Rollback;
    RtlZeroMemory(opened, sizeof(*opened));
    opened->Magic = APPLE_AGX_OPEN_ALLOCATION_MAGIC;
    opened->Device = device;
    opened->RuntimeAllocation = info->hAllocation;
    opened->Description = *description;
    opened->ReadOnly = OpenAllocation->Flags.ReadOnly ? TRUE : FALSE;
    info->hDeviceSpecificAllocation = opened;
    InterlockedIncrement(&device->AllocationCount);
  }
  mutableOpenAllocation->SubresourceOffset = 0;
  mutableOpenAllocation->Pitch =
      ((APPLE_AGX_OPEN_ALLOCATION *)
           OpenAllocation->pOpenAllocation[0].hDeviceSpecificAllocation)
          ->Description.Pitch;
  return STATUS_SUCCESS;

Rollback:
  while (index != 0) {
    APPLE_AGX_OPEN_ALLOCATION *opened;
    --index;
    opened = (APPLE_AGX_OPEN_ALLOCATION *)
        OpenAllocation->pOpenAllocation[index].hDeviceSpecificAllocation;
    if (opened != NULL) {
      opened->Magic = 0;
      ExFreePoolWithTag(opened, APPLE_AGX_POOL_TAG);
      OpenAllocation->pOpenAllocation[index].hDeviceSpecificAllocation = NULL;
      InterlockedDecrement(&device->AllocationCount);
    }
  }
  return STATUS_INVALID_PARAMETER;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCloseAllocation(
    HANDLE Device, const DXGKARG_CLOSEALLOCATION *CloseAllocation) {
  APPLE_AGX_DEVICE *device = (APPLE_AGX_DEVICE *)Device;
  UINT index;

  if (device == NULL || device->Magic != APPLE_AGX_DEVICE_MAGIC ||
      CloseAllocation == NULL || CloseAllocation->NumAllocations == 0 ||
      CloseAllocation->pOpenHandleList == NULL)
    return STATUS_INVALID_PARAMETER;
  for (index = 0; index < CloseAllocation->NumAllocations; ++index) {
    APPLE_AGX_OPEN_ALLOCATION *opened = (APPLE_AGX_OPEN_ALLOCATION *)
        CloseAllocation->pOpenHandleList[index];
    if (opened == NULL || opened->Magic != APPLE_AGX_OPEN_ALLOCATION_MAGIC ||
        opened->Device != device)
      return STATUS_INVALID_PARAMETER;
  }
  for (index = 0; index < CloseAllocation->NumAllocations; ++index) {
    APPLE_AGX_OPEN_ALLOCATION *opened = (APPLE_AGX_OPEN_ALLOCATION *)
        CloseAllocation->pOpenHandleList[index];
    opened->Magic = 0;
    ExFreePoolWithTag(opened, APPLE_AGX_POOL_TAG);
    InterlockedDecrement(&device->AllocationCount);
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiCreateContext(
    HANDLE Device, DXGKARG_CREATECONTEXT *CreateContext) {
  APPLE_AGX_DEVICE *device = (APPLE_AGX_DEVICE *)Device;
  APPLE_AGX_CONTEXT *context;
  APPLE_AGX_ADAPTER *adapter;
  KIRQL oldIrql;
  BOOLEAN created;
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  BOOLEAN oneShot = FALSE;
#endif

  if (device == NULL || device->Magic != APPLE_AGX_DEVICE_MAGIC ||
      CreateContext == NULL)
    return STATUS_INVALID_PARAMETER;
  adapter = device->Adapter;
  if (adapter == NULL)
    return STATUS_INVALID_DEVICE_STATE;

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (CreateContext->pPrivateDriverData != NULL ||
      CreateContext->PrivateDriverDataSize != 0u) {
    if (!AppleAgxOneShotTokenValid(
            CreateContext->pPrivateDriverData,
            CreateContext->PrivateDriverDataSize, CreateContext->NodeOrdinal,
            CreateContext->EngineAffinity) ||
        InterlockedCompareExchange(&adapter->OneShotPhase,
                                   AppleAgxOneShotArmed,
                                   AppleAgxOneShotArmed) !=
            AppleAgxOneShotArmed)
      return STATUS_ACCESS_DENIED;
    oneShot = TRUE;
  }
#endif

  context = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*context),
                            APPLE_AGX_POOL_TAG);
  if (context == NULL)
    return STATUS_INSUFFICIENT_RESOURCES;
  RtlZeroMemory(context, sizeof(*context));
  context->Magic = APPLE_AGX_CONTEXT_MAGIC;
  context->Device = device;
  context->RuntimeContext = CreateContext->hContext;
  AppleAgxSchedulerContextInitialize(&context->SchedulerContext);

  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  created = AppleAgxSchedulerCreateContext(
      &adapter->Scheduler, &context->SchedulerContext,
      CreateContext->NodeOrdinal, CreateContext->EngineAffinity);
  if (created)
    ++device->ContextCount;
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
  if (!created) {
    context->Magic = 0;
    ExFreePoolWithTag(context, APPLE_AGX_POOL_TAG);
    return STATUS_INVALID_PARAMETER;
  }

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (oneShot) {
    if (InterlockedCompareExchange(&adapter->OneShotContextClaimed, 1, 0) !=
        0) {
      KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
      (void)AppleAgxSchedulerDestroyContext(
          &adapter->Scheduler, &context->SchedulerContext);
      if (device->ContextCount != 0)
        --device->ContextCount;
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      context->Magic = 0;
      ExFreePoolWithTag(context, APPLE_AGX_POOL_TAG);
      return STATUS_ACCESS_DENIED;
    }
    context->OneShotTestContext = TRUE;
    adapter->OneShotContext = context;
  }
#endif

  RtlZeroMemory(&CreateContext->ContextInfo,
                sizeof(CreateContext->ContextInfo));
  CreateContext->ContextInfo.DmaBufferSize =
      APPLE_AGX_ADMISSION_DMA_BUFFER_SIZE;
  /*
   * This is a physical-address engine.  A zero segment set asks VidMm for a
   * contiguous, page-locked system-memory DMA buffer.  DXGK_CONTEXTINFO only
   * permits aperture segments here; the local Segment 2 is therefore not a
   * legal DMA-buffer segment even though resident GDI allocations live there.
   */
  CreateContext->ContextInfo.DmaBufferSegmentSet = 0;
  if (CreateContext->Flags.GdiContext
#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
      || context->OneShotTestContext
#endif
  ) {
    /*
     * SubmitCommand cannot map a Segment-0 DMA physical address back to a
     * supported CPU VA.  Keep the final translated bytes in WDDM-owned,
     * nonpaged private data across RenderKm -> Patch -> SubmitCommand.
     */
    CreateContext->ContextInfo.DmaBufferPrivateDataSize =
        APPLE_AGX_GDI_DMA_PRIVATE_SIZE;
    /* DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT is exactly 256. */
    CreateContext->ContextInfo.AllocationListSize =
        APPLE_AGX_GDI_ALLOCATION_LIST_SIZE;
    CreateContext->ContextInfo.PatchLocationListSize =
        APPLE_AGX_GDI_PATCH_LIST_SIZE;
  } else {
    CreateContext->ContextInfo.DmaBufferPrivateDataSize = 0u;
    CreateContext->ContextInfo.AllocationListSize =
        APPLE_AGX_ADMISSION_ALLOCATION_LIST_SIZE;
    CreateContext->ContextInfo.PatchLocationListSize =
        APPLE_AGX_ADMISSION_PATCH_LIST_SIZE;
  }
  CreateContext->ContextInfo.PagingCompanionNodeId = 0;
  CreateContext->hContext = context;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiDestroyContext(HANDLE Context) {
  APPLE_AGX_CONTEXT *context = (APPLE_AGX_CONTEXT *)Context;
  APPLE_AGX_DEVICE *device;
  APPLE_AGX_ADAPTER *adapter;
  KIRQL oldIrql;
  BOOLEAN destroyed;

  if (context == NULL || context->Magic != APPLE_AGX_CONTEXT_MAGIC ||
      context->Device == NULL)
    return STATUS_INVALID_PARAMETER;
  device = context->Device;
  if (device->Magic != APPLE_AGX_DEVICE_MAGIC || device->Adapter == NULL)
    return STATUS_INVALID_DEVICE_STATE;
  adapter = device->Adapter;

#if defined(APPLE_AGX_ONE_SHOT_QUALIFICATION)
  if (context->OneShotTestContext) {
    KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
    if (adapter->OneShotContext != context ||
        adapter->OneShotPhase == AppleAgxOneShotInFlight) {
      KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
      return STATUS_DEVICE_BUSY;
    }
    if (adapter->OneShotPhase == AppleAgxOneShotArmed ||
        adapter->OneShotPhase == AppleAgxOneShotRenderAccepted ||
        adapter->OneShotPhase == AppleAgxOneShotPatchInProgress ||
        adapter->OneShotPhase == AppleAgxOneShotPatched)
      adapter->OneShotPhase = AppleAgxOneShotQuiescedRetired;
    adapter->OneShotContext = NULL;
    KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
  }
#endif

  KeAcquireSpinLock(&adapter->SchedulerLock, &oldIrql);
  destroyed = AppleAgxSchedulerDestroyContext(
      &adapter->Scheduler, &context->SchedulerContext);
  if (destroyed && device->ContextCount != 0)
    --device->ContextCount;
  KeReleaseSpinLock(&adapter->SchedulerLock, oldIrql);
  if (!destroyed)
    return STATUS_INVALID_DEVICE_STATE;

  context->Magic = 0;
  ExFreePoolWithTag(context, APPLE_AGX_POOL_TAG);
  return STATUS_SUCCESS;
}
