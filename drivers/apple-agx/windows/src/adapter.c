#include "apple_agx_driver.h"

_Use_decl_annotations_ NTSTATUS AppleAgxDdiAddDevice(
    PDEVICE_OBJECT PhysicalDeviceObject, PVOID *MiniportDeviceContext) {
  APPLE_AGX_ADAPTER *adapter;

  if (PhysicalDeviceObject == NULL || MiniportDeviceContext == NULL)
    return STATUS_INVALID_PARAMETER;

#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordAddDeviceBoundary(PhysicalDeviceObject, AppleAgxAddEntered,
                                  STATUS_PENDING);
#endif

  adapter = ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*adapter),
                            APPLE_AGX_POOL_TAG);
  if (adapter == NULL) {
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
    AppleAgxRecordAddDeviceBoundary(PhysicalDeviceObject, AppleAgxAddReturned,
                                    STATUS_INSUFFICIENT_RESOURCES);
#endif
    return STATUS_INSUFFICIENT_RESOURCES;
  }

  RtlZeroMemory(adapter, sizeof(*adapter));
  adapter->PhysicalDeviceObject = PhysicalDeviceObject;
  AppleAgxStateInitialize(&adapter->State);
  AppleAgxSchedulerInitialize(&adapter->Scheduler);
  AppleAgxBackendRuntimeInitialize(&adapter->BackendRuntime,
                                   APPLE_AGX_RENDER_CONTEXT_ID);
  KeInitializeSpinLock(&adapter->SchedulerLock);
  *MiniportDeviceContext = adapter;
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordAddDeviceBoundary(PhysicalDeviceObject, AppleAgxAddReturned,
                                  STATUS_SUCCESS);
#endif
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiStartDevice(
    PVOID MiniportDeviceContext, PDXGK_START_INFO DxgkStartInfo,
    PDXGKRNL_INTERFACE DxgkInterface, PULONG NumberOfVideoPresentSources,
    PULONG NumberOfChildren) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)MiniportDeviceContext;
  DXGK_DEVICE_INFO deviceInfo;
  NTSTATUS status;
#if !defined(APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS)
  APPLE_AGX_BACKEND_MEMORY_SYNC_IO memorySync;
#endif

  if (adapter == NULL || DxgkStartInfo == NULL || DxgkInterface == NULL ||
      NumberOfVideoPresentSources == NULL || NumberOfChildren == NULL)
    return STATUS_INVALID_PARAMETER;

#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartEntered, STATUS_SUCCESS);
#endif

  *NumberOfVideoPresentSources = 0;
  *NumberOfChildren = 0;
  RtlZeroMemory(&deviceInfo, sizeof(deviceInfo));
  status = DxgkInterface->DxgkCbGetDeviceInformation(
      DxgkInterface->DeviceHandle, &deviceInfo);
  if (!NT_SUCCESS(status)) {
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartDeviceInformation, status);
#endif
    return status;
  }
  adapter->DxgkInterface = *DxgkInterface;
  adapter->DxgkInterfaceValid = TRUE;
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartDeviceInformation,
                                    STATUS_SUCCESS);
  AppleAgxRecordTranslatedResources(adapter->PhysicalDeviceObject,
                                    deviceInfo.TranslatedResourceList);
#endif

  status =
      AppleAgxValidateTranslatedResources(deviceInfo.TranslatedResourceList);
  if (!NT_SUCCESS(status)) {
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartResourcesValidated, status);
#endif
    return status;
  }
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartResourcesValidated,
                                    STATUS_SUCCESS);
#endif

  if (!AppleAgxStateValidateResources(&adapter->State)) {
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartStateValidated,
                                      STATUS_INVALID_DEVICE_STATE);
#endif
    return STATUS_INVALID_DEVICE_STATE;
  }
#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartStateValidated,
                                    STATUS_SUCCESS);
#endif

#ifdef APPLE_AGX_G2_LIFECYCLE_QUALIFICATION
  /*
   * Clean full-WDDM admission gate.  The exact resources and ownership state
   * have been validated, but no AGX register, firmware, address space, queue,
   * or interrupt is touched.  A render-only adapter has no VidPn sources or
   * children at this gate, so successful PnP admission is safe and reversible.
   */
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartAdmitted, STATUS_SUCCESS);
  return STATUS_SUCCESS;
#else

#ifdef APPLE_AGX_G2_POWER_QUALIFICATION
  {
    PHYSICAL_ADDRESS powerBrokerAddress = {0};

    status = AppleAgxGetPowerBrokerAddress(deviceInfo.TranslatedResourceList,
                                           &powerBrokerAddress);
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartBrokerAddress, status);
    if (NT_SUCCESS(status)) {
      status = AppleAgxQualifyPowerBroker(DxgkInterface, powerBrokerAddress);
      AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                        AppleAgxStartBrokerTransaction, status);
    }
    if (!NT_SUCCESS(status)) {
      AppleAgxStateInitialize(&adapter->State);
      return status;
    }
  }
#endif

#ifdef APPLE_AGX_G2_MMIO_QUALIFICATION
  adapter->DxgkInterface = *DxgkInterface;
  adapter->DxgkInterfaceValid = TRUE;
  status = AppleAgxQualifyMmioMapping(&adapter->DxgkInterface,
                                      &adapter->MappingState);
  AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                  AppleAgxMmioMapped, status,
                                  &adapter->MappingState);
  if (NT_SUCCESS(status)) {
    AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                    AppleAgxMmioSubviewValidated,
                                    STATUS_SUCCESS, &adapter->MappingState);
    status = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                        &adapter->MappingState);
    AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                    AppleAgxMmioUnmapped, status, NULL);
  }
  if (!NT_SUCCESS(status)) {
    AppleAgxStateInitialize(&adapter->State);
    return status;
  }
  RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
  adapter->DxgkInterfaceValid = FALSE;
#endif

#ifdef APPLE_AGX_G2_FIRMWARE_QUALIFICATION
  {
    ULONG cpuStatus = 0;
    NTSTATUS unmapStatus;

    adapter->DxgkInterface = *DxgkInterface;
    adapter->DxgkInterfaceValid = TRUE;
    status = AppleAgxQualifyMmioMapping(&adapter->DxgkInterface,
                                        &adapter->MappingState);
    if (NT_SUCCESS(status))
      status = AppleAgxQualifyAscCpuStatus(
          adapter->MappingState.AscBase, J313_AGX_G2_ASC_MMIO_SIZE, &cpuStatus);
    AppleAgxRecordAscCpuStatus(adapter->PhysicalDeviceObject, status,
                               cpuStatus);
    unmapStatus = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                             &adapter->MappingState);
    if (NT_SUCCESS(status))
      status = unmapStatus;
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    if (!NT_SUCCESS(status)) {
      AppleAgxStateInitialize(&adapter->State);
      return status;
    }
  }
#endif

#ifdef APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION
  {
    APPLE_AGX_POWER_SESSION powerSession = {0};
    PHYSICAL_ADDRESS powerBrokerAddress = {0};
    ULONG cpuStatus = 0;
    NTSTATUS powerEndStatus = STATUS_SUCCESS;
    NTSTATUS unmapStatus = STATUS_SUCCESS;
    BOOLEAN powerSessionStarted = FALSE;

    adapter->DxgkInterface = *DxgkInterface;
    adapter->DxgkInterfaceValid = TRUE;
    status = AppleAgxQualifyMmioMapping(&adapter->DxgkInterface,
                                        &adapter->MappingState);
    AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                    AppleAgxMmioMapped, status,
                                    &adapter->MappingState);
    if (NT_SUCCESS(status))
      AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                      AppleAgxMmioSubviewValidated,
                                      STATUS_SUCCESS, &adapter->MappingState);
    if (NT_SUCCESS(status)) {
      status = AppleAgxGetPowerBrokerAddress(deviceInfo.TranslatedResourceList,
                                             &powerBrokerAddress);
      AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                        AppleAgxStartBrokerAddress, status);
    }
    if (NT_SUCCESS(status)) {
      status = AppleAgxPowerSessionBegin(&adapter->DxgkInterface,
                                         powerBrokerAddress, &powerSession);
      powerSessionStarted = NT_SUCCESS(status);
      AppleAgxRecordPowerSession(adapter->PhysicalDeviceObject,
                                 AppleAgxPowerReceiptAcquired, status);
      AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                        AppleAgxStartBrokerTransaction, status);
      AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                        AppleAgxStartPowerAcquired, status);
    }
    if (NT_SUCCESS(status))
      status = AppleAgxQualifyAscCpuStatus(
          adapter->MappingState.AscBase, J313_AGX_G2_ASC_MMIO_SIZE, &cpuStatus);
    AppleAgxRecordAscCpuStatus(adapter->PhysicalDeviceObject, status,
                               cpuStatus);

    if (powerSessionStarted)
      powerEndStatus =
          AppleAgxPowerSessionEnd(&adapter->DxgkInterface, &powerSession);
    AppleAgxRecordPowerSession(adapter->PhysicalDeviceObject,
                               AppleAgxPowerReceiptReleased, powerEndStatus);
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartPowerReleased,
                                      powerEndStatus);
    if (NT_SUCCESS(status))
      status = powerEndStatus;

    unmapStatus = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                             &adapter->MappingState);
    AppleAgxRecordMmioQualification(adapter->PhysicalDeviceObject,
                                    AppleAgxMmioUnmapped, unmapStatus, NULL);
    if (NT_SUCCESS(status))
      status = unmapStatus;
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    if (!NT_SUCCESS(status)) {
      AppleAgxStateInitialize(&adapter->State);
      return status;
    }
  }
#endif

#ifdef APPLE_AGX_G2_UAT_SNAPSHOT_QUALIFICATION
  {
    APPLE_AGX_CONFIG_SNAPSHOT configSnapshot = {0};
    APPLE_AGX_UAT_ROOT_SNAPSHOT rootSnapshot = {0};
    PHYSICAL_ADDRESS powerBrokerAddress = {0};
    PHYSICAL_ADDRESS gpuRegionAddress = {0};
    NTSTATUS configStatus;
    NTSTATUS snapshotStatus = STATUS_UNSUCCESSFUL;

    status = AppleAgxGetPowerBrokerAddress(deviceInfo.TranslatedResourceList,
                                           &powerBrokerAddress);
    configStatus = status;
    if (NT_SUCCESS(configStatus))
      configStatus = AppleAgxGetGpuRegionAddress(
          deviceInfo.TranslatedResourceList, &gpuRegionAddress);
    if (NT_SUCCESS(configStatus))
      configStatus = AppleAgxReadConfigSnapshot(
          DxgkInterface, powerBrokerAddress, &configSnapshot);
    if (NT_SUCCESS(configStatus))
      snapshotStatus = AppleAgxWindowsInspectUatRoots(
          DxgkInterface, gpuRegionAddress, &configSnapshot, &rootSnapshot);
    AppleAgxRecordUatRootSnapshot(adapter->PhysicalDeviceObject, configStatus,
                                  snapshotStatus, &rootSnapshot);
    if (!NT_SUCCESS(configStatus)) {
      AppleAgxStateInitialize(&adapter->State);
      return configStatus;
    }
    if (!NT_SUCCESS(snapshotStatus)) {
      AppleAgxStateInitialize(&adapter->State);
      return snapshotStatus;
    }
  }
#endif

#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION
  {
    APPLE_AGX_RTKIT_QUALIFICATION_RESULT rtkitResult = {0};
    APPLE_AGX_POWER_SESSION powerSession = {0};
    PHYSICAL_ADDRESS powerBrokerAddress = {0};
    NTSTATUS powerEndStatus = STATUS_SUCCESS;
    NTSTATUS unmapStatus = STATUS_SUCCESS;
    BOOLEAN powerSessionStarted = FALSE;
    BOOLEAN rtkitAttempted = FALSE;

    adapter->DxgkInterface = *DxgkInterface;
    adapter->DxgkInterfaceValid = TRUE;
    status = AppleAgxQualifyMmioMapping(&adapter->DxgkInterface,
                                        &adapter->MappingState);
    if (NT_SUCCESS(status))
      status = AppleAgxGetPowerBrokerAddress(deviceInfo.TranslatedResourceList,
                                             &powerBrokerAddress);
    if (NT_SUCCESS(status)) {
      status = AppleAgxPowerSessionBegin(&adapter->DxgkInterface,
                                         powerBrokerAddress, &powerSession);
      powerSessionStarted = NT_SUCCESS(status);
    }
    if (NT_SUCCESS(status)) {
      rtkitAttempted = TRUE;
      status = AppleAgxQualifyRtkitReadyStop(
          adapter->MappingState.AscBase, J313_AGX_G2_ASC_MMIO_SIZE,
          &rtkitResult);
    }
    if (rtkitAttempted)
      AppleAgxRecordRtkitQualification(adapter->PhysicalDeviceObject,
                                       &rtkitResult);
    if (powerSessionStarted)
      powerEndStatus =
          AppleAgxPowerSessionEnd(&adapter->DxgkInterface, &powerSession);
    if (NT_SUCCESS(status))
      status = powerEndStatus;
    unmapStatus = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                             &adapter->MappingState);
    if (NT_SUCCESS(status))
      status = unmapStatus;
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                      AppleAgxStartBrokerTransaction, status);
    if (!NT_SUCCESS(status)) {
      AppleAgxStateInitialize(&adapter->State);
      return status;
    }
  }
#endif

#if !defined(APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS)
  /*
   * The normal full-driver build owns the complete VidMm backing contract for
   * the lifetime of the started adapter.  QuerySegment4 and MapAperture2 are
   * not truthful until this succeeds, so admission is atomic with creation.
   */
  status = AppleAgxSubmissionResourcesInitialize(
      adapter, DxgkStartInfo->RequiredDmaQueueEntry);
  if (!NT_SUCCESS(status)) {
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    AppleAgxStateInitialize(&adapter->State);
    return status;
  }
  status = AppleAgxWindowsGdiMemoryPoolCreate(
      adapter, APPLE_AGX_GDI_POOL_SIZE);
  if (!NT_SUCCESS(status)) {
    AppleAgxSubmissionResourcesDestroy(adapter);
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    AppleAgxStateInitialize(&adapter->State);
    return status;
  }
  status = AppleAgxWindowsBackendMemorySyncInitialize(adapter, &memorySync);
  if (!NT_SUCCESS(status) ||
      !AppleAgxBackendMemoryBridgeInitialize(
          &adapter->BackendMemory, &adapter->GdiMemoryPool.Object,
          &adapter->RenderTemplateRoots, &memorySync)) {
    (void)AppleAgxWindowsGdiMemoryPoolDestroy(adapter);
    AppleAgxSubmissionResourcesDestroy(adapter);
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    AppleAgxStateInitialize(&adapter->State);
    return STATUS_INVALID_DEVICE_STATE;
  }
  status = AppleAgxWindowsBackendStart(adapter);
  if (!NT_SUCCESS(status)) {
    NTSTATUS backendStopStatus = AppleAgxWindowsBackendStop(adapter);
    if (!NT_SUCCESS(backendStopStatus))
      return backendStopStatus;
    (void)AppleAgxWindowsGdiMemoryPoolDestroy(adapter);
    AppleAgxSubmissionResourcesDestroy(adapter);
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
    AppleAgxStateInitialize(&adapter->State);
    return status;
  }
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartAdmitted, STATUS_SUCCESS);
  return STATUS_SUCCESS;
#else

  /*
   * This remains enumeration-only.  A qualification build may execute the
   * bounded ON/QUERY/OFF broker receipt above, but firmware, UAT, queues and
   * render callbacks remain unavailable.
   */
  RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
  adapter->DxgkInterfaceValid = FALSE;
  AppleAgxStateInitialize(&adapter->State);
  AppleAgxRecordStartDeviceBoundary(adapter->PhysicalDeviceObject,
                                    AppleAgxStartFailClosed,
                                    STATUS_NOT_SUPPORTED);
  return STATUS_NOT_SUPPORTED;
#endif
#endif /* APPLE_AGX_G2_LIFECYCLE_QUALIFICATION */
}

_Use_decl_annotations_ NTSTATUS
AppleAgxDdiStopDevice(PVOID MiniportDeviceContext) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)MiniportDeviceContext;
  NTSTATUS status = STATUS_SUCCESS;
  NTSTATUS cleanupStatus;
  if (adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  AppleAgxSubmissionAdmissionStop(adapter);
  cleanupStatus = AppleAgxWindowsBackendStop(adapter);
  if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
    status = cleanupStatus;
  AppleAgxSubmissionResourcesDestroy(adapter);
  if (adapter->GdiMemoryPool.Active) {
    cleanupStatus = AppleAgxWindowsGdiMemoryPoolDestroy(adapter);
    if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
      status = cleanupStatus;
  }
#if defined(APPLE_AGX_G2_MMIO_QUALIFICATION) ||                                \
    defined(APPLE_AGX_G2_FIRMWARE_QUALIFICATION) ||                            \
    defined(APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION) ||                    \
    defined(APPLE_AGX_G2_RTKIT_QUALIFICATION)
  if (adapter->DxgkInterfaceValid) {
    cleanupStatus = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                               &adapter->MappingState);
    if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
      status = cleanupStatus;
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
  }
#endif
  RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
  adapter->DxgkInterfaceValid = FALSE;
  AppleAgxStateInitialize(&adapter->State);
  AppleAgxSchedulerInitialize(&adapter->Scheduler);
  return status;
}

_Use_decl_annotations_ NTSTATUS
AppleAgxDdiRemoveDevice(PVOID MiniportDeviceContext) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)MiniportDeviceContext;
  NTSTATUS status = STATUS_SUCCESS;
  NTSTATUS cleanupStatus;
  if (adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  AppleAgxSubmissionAdmissionStop(adapter);
  cleanupStatus = AppleAgxWindowsBackendStop(adapter);
  if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
    status = cleanupStatus;
  AppleAgxSubmissionResourcesDestroy(adapter);
  if (adapter->GdiMemoryPool.Active) {
    cleanupStatus = AppleAgxWindowsGdiMemoryPoolDestroy(adapter);
    if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
      status = cleanupStatus;
  }
#if defined(APPLE_AGX_G2_MMIO_QUALIFICATION) ||                                \
    defined(APPLE_AGX_G2_FIRMWARE_QUALIFICATION) ||                            \
    defined(APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION) ||                    \
    defined(APPLE_AGX_G2_RTKIT_QUALIFICATION)
  if (adapter->DxgkInterfaceValid) {
    cleanupStatus = AppleAgxReleaseMmioMapping(&adapter->DxgkInterface,
                                               &adapter->MappingState);
    if (NT_SUCCESS(status) && !NT_SUCCESS(cleanupStatus))
      status = cleanupStatus;
    RtlZeroMemory(&adapter->DxgkInterface, sizeof(adapter->DxgkInterface));
    adapter->DxgkInterfaceValid = FALSE;
  }
#endif
  AppleAgxStateInitialize(&adapter->State);
  AppleAgxSchedulerInitialize(&adapter->Scheduler);
  ExFreePoolWithTag(adapter, APPLE_AGX_POOL_TAG);
  return status;
}

_Use_decl_annotations_ NTSTATUS
AppleAgxDdiDispatchIoRequest(PVOID MiniportDeviceContext, ULONG VidPnSourceId,
                             PVIDEO_REQUEST_PACKET VideoRequestPacket) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(VidPnSourceId);
  UNREFERENCED_PARAMETER(VideoRequestPacket);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ BOOLEAN
AppleAgxDdiInterruptRoutine(PVOID MiniportDeviceContext, ULONG MessageNumber) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(MessageNumber);
  return FALSE;
}

_Use_decl_annotations_ VOID AppleAgxDdiDpcRoutine(PVOID MiniportDeviceContext) {
  APPLE_AGX_ADAPTER *adapter =
      (APPLE_AGX_ADAPTER *)MiniportDeviceContext;
  if (adapter == NULL || !adapter->DxgkInterfaceValid ||
      adapter->DxgkInterface.DxgkCbNotifyDpc == NULL)
    return;
  adapter->DxgkInterface.DxgkCbNotifyDpc(
      adapter->DxgkInterface.DeviceHandle);
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryChildRelations(
    PVOID MiniportDeviceContext, PDXGK_CHILD_DESCRIPTOR ChildRelations,
    ULONG ChildRelationsSize) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(ChildRelations);
  UNREFERENCED_PARAMETER(ChildRelationsSize);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryChildStatus(
    PVOID MiniportDeviceContext, PDXGK_CHILD_STATUS ChildStatus,
    BOOLEAN NonDestructiveOnly) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(ChildStatus);
  UNREFERENCED_PARAMETER(NonDestructiveOnly);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS
AppleAgxDdiQueryDeviceDescriptor(PVOID MiniportDeviceContext, ULONG ChildUid,
                                 PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(ChildUid);
  UNREFERENCED_PARAMETER(DeviceDescriptor);
  return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiSetPowerState(
    PVOID MiniportDeviceContext, ULONG DeviceUid,
    DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType) {
  UNREFERENCED_PARAMETER(MiniportDeviceContext);
  UNREFERENCED_PARAMETER(DeviceUid);
  UNREFERENCED_PARAMETER(DevicePowerState);
  UNREFERENCED_PARAMETER(ActionType);
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ VOID
AppleAgxDdiResetDevice(PVOID MiniportDeviceContext) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)MiniportDeviceContext;
  /* ANY_IRQL: passive backend teardown belongs to StopDevice. */
  if (adapter != NULL)
    InterlockedExchange(&adapter->ResetRequested, 1);
}

_Use_decl_annotations_ VOID AppleAgxDdiUnload(VOID) {}

_Use_decl_annotations_ NTSTATUS AppleAgxDdiQueryAdapterInfo(
    HANDLE Adapter, const DXGKARG_QUERYADAPTERINFO *QueryAdapterInfo) {
  APPLE_AGX_ADAPTER *adapter = (APPLE_AGX_ADAPTER *)Adapter;
  NTSTATUS status = STATUS_NOT_SUPPORTED;

  if (adapter == NULL || QueryAdapterInfo == NULL)
    return STATUS_INVALID_PARAMETER;

  if (QueryAdapterInfo->Type == DXGKQAITYPE_DRIVERCAPS) {
    DXGK_DRIVERCAPS *caps;

    if (QueryAdapterInfo->pOutputData == NULL ||
        QueryAdapterInfo->OutputDataSize < sizeof(DXGK_DRIVERCAPS)) {
      status = STATUS_BUFFER_TOO_SMALL;
    } else {
      caps = (DXGK_DRIVERCAPS *)QueryAdapterInfo->pOutputData;
      RtlZeroMemory(caps, sizeof(*caps));
      /*
       * The current render-only adapter exposes one independently resettable
       * engine and a software-completing render queue.  Advertise the context,
       * RenderKm and fence-completion group atomically.  The queue completes
       * each DMA buffer synchronously and the preemption DDI prevents any
       * later queued DMA buffer from starting, so DMA-buffer-boundary
       * graphics preemption is the coarsest truthful capability.  Compute,
       * cancellation, paging and virtual submission remain disabled.
       */
      caps->HighestAcceptableAddress.QuadPart = -1;
      /* Reserved for interface versions Windows 7 and newer. */
      caps->WDDMVersion = 0;
      caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
      caps->MaxAllocationListSlotId = 5u;
      caps->SchedulingCaps.MultiEngineAware = 1;
      caps->SchedulingCaps.PreemptionAware = 1;
      caps->PreemptionCaps.GraphicsPreemptionGranularity =
          D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
      caps->PreemptionCaps.ComputePreemptionGranularity =
          D3DKMDT_COMPUTE_PREEMPTION_NONE;
      /*
       * Render-only WDDM adapters must use the MMIO flip model.  The paired
       * Present DDI validates that dxgkrnl supplied no DMA buffer and performs
       * no hardware access; the adapter has no VidPn sources at this gate.
       */
      caps->FlipCaps.FlipOnVSyncMmIo = TRUE;
      /*
       * A registered RenderKm/Patch/Submit group is not sufficient to claim
       * kernel-mode command-buffer support.  The physical paging executor,
       * immutable command arena and hardware completion path are not yet one
       * coherent contract, so keep the capability truthfully disabled.
       */
      caps->PresentationCaps.SupportKernelModeCommandBuffer = 0;
      caps->SupportPerEngineTDR = TRUE;
      /* Logical ADL/IOMMU remapping is not implemented. */
      caps->MemoryManagementCaps.MapAperture2Supported = 0;
      status = STATUS_SUCCESS;
    }
  } else if (QueryAdapterInfo->Type == DXGKQAITYPE_QUERYSEGMENT4) {
    status = AppleAgxDdiQuerySegment4(adapter, QueryAdapterInfo);
  } else if (QueryAdapterInfo->Type == DXGKQAITYPE_WDDMDEVICECAPS) {
    DXGK_WDDMDEVICECAPS *caps;

    if (QueryAdapterInfo->pOutputData == NULL ||
        QueryAdapterInfo->OutputDataSize < sizeof(DXGK_WDDMDEVICECAPS)) {
      status = STATUS_BUFFER_TOO_SMALL;
    } else {
      caps = (DXGK_WDDMDEVICECAPS *)QueryAdapterInfo->pOutputData;
      RtlZeroMemory(caps, sizeof(*caps));
      caps->WDDMVersion = DXGKDDI_WDDMv3_0;
      status = STATUS_SUCCESS;
    }
  }

#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS
  AppleAgxRecordQueryAdapterInfoBoundary(
      adapter->PhysicalDeviceObject, QueryAdapterInfo->Type,
      QueryAdapterInfo->OutputDataSize, status);
#endif
  return status;
}
