#include "render_admission.h"
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
#include "render_ddi_status_wrappers.h"
#endif

DRIVER_INITIALIZE DriverEntry;
#pragma alloc_text(INIT, DriverEntry)

#if ADMISSION_GPUVA_G1B_PAGE_PROFILE == 0
C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 1296);
#else
C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 1544);
#endif

_Use_decl_annotations_ NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject,
                                             PUNICODE_STRING RegistryPath) {
  DRIVER_INITIALIZATION_DATA initialization;
  NTSTATUS status;

  AdmissionRecordService(RegistryPath, L"Wom1CleanDriverEntryStage", 1);
  PAGED_CODE();
  RtlZeroMemory(&initialization, sizeof(initialization));
  initialization.Version = ADMISSION_G1B_INTERFACE_VERSION;
  initialization.DxgkDdiAddDevice = AdmissionDdiAddDevice;
  initialization.DxgkDdiStartDevice = AdmissionDdiStartDeviceGated;
  initialization.DxgkDdiStopDevice = AdmissionDdiStopDevice;
  initialization.DxgkDdiRemoveDevice = AdmissionDdiRemoveDevice;
  initialization.DxgkDdiDispatchIoRequest = AdmissionDdiDispatchIoRequest;
  initialization.DxgkDdiInterruptRoutine = AdmissionDdiInterruptRoutine;
  initialization.DxgkDdiDpcRoutine = AdmissionDdiDpcRoutine;
  initialization.DxgkDdiQueryChildRelations = AdmissionDdiQueryChildRelations;
  initialization.DxgkDdiQueryChildStatus = AdmissionDdiQueryChildStatus;
  initialization.DxgkDdiQueryDeviceDescriptor = AdmissionDdiQueryDeviceDescriptor;
  initialization.DxgkDdiSetPowerState = AdmissionDdiSetPowerState;
  initialization.DxgkDdiResetDevice = AdmissionDdiResetDevice;
  initialization.DxgkDdiUnload = AdmissionDdiUnload;
  initialization.DxgkDdiQueryAdapterInfo = AdmissionDdiQueryAdapterInfo;
  initialization.DxgkDdiSetPalette = AdmissionDdiSetPalette;
  initialization.DxgkDdiSetPointerPosition = AdmissionDdiSetPointerPosition;
  initialization.DxgkDdiSetPointerShape = AdmissionDdiSetPointerShape;
  initialization.DxgkDdiIsSupportedVidPn =
      AdmissionTraceDdiIsSupportedVidPn;
  initialization.DxgkDdiRecommendFunctionalVidPn =
      AdmissionTraceDdiRecommendFunctionalVidPn;
  initialization.DxgkDdiEnumVidPnCofuncModality =
      AdmissionTraceDdiEnumVidPnCofuncModality;
  initialization.DxgkDdiSetVidPnSourceVisibility =
      AdmissionTraceDdiSetVidPnSourceVisibility;
  initialization.DxgkDdiCommitVidPn = AdmissionTraceDdiCommitVidPn;
  initialization.DxgkDdiUpdateActiveVidPnPresentPath =
      AdmissionTraceDdiUpdateActiveVidPnPresentPath;
  initialization.DxgkDdiRecommendMonitorModes =
      AdmissionTraceDdiRecommendMonitorModes;
  initialization.DxgkDdiUpdateMonitorLinkInfo =
      AdmissionTraceDdiUpdateMonitorLinkInfo;
  initialization.DxgkDdiGetScanLine = AdmissionDdiGetScanLine;
  initialization.DxgkDdiStopCapture = AdmissionDdiStopCapture;
  initialization.DxgkDdiQueryVidPnHWCapability =
      AdmissionTraceDdiQueryVidPnHWCapability;
  initialization.DxgkDdiSetVidPnSourceAddress =
      AdmissionDdiSetVidPnSourceAddress;
  initialization.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 =
      AdmissionDdiSetVidPnSourceAddressWithMultiPlaneOverlay3;
  /* S2: registered unconditionally (the Wom1MpoTwoPlanes decision is made
   * at StartDevice).  dxgkrnl calls neither while DRIVERCAPS.SupportMulti
   * PlaneOverlay is FALSE (R22: GetMultiPlaneOverlayCaps+0x88,
   * CheckMultiPlaneOverlaySupport3+0x5c); its adapter-start MPO checks
   * run only when the cap is set (DXGADAPTER::Initialize+0x1838..0x1a98). */
  initialization.DxgkDdiCheckMultiPlaneOverlaySupport3 =
      AdmissionDdiCheckMultiPlaneOverlaySupport3;
  initialization.DxgkDdiGetMultiPlaneOverlayCaps =
      AdmissionDdiGetMultiPlaneOverlayCaps;
  initialization.DxgkDdiStopDeviceAndReleasePostDisplayOwnership =
      AdmissionDdiStopDeviceAndReleasePostDisplayOwnership;
  initialization.DxgkDdiNotifyAcpiEvent = AdmissionDdiNotifyAcpiEvent;
  initialization.DxgkDdiQueryInterface = AdmissionDdiQueryInterface;
  initialization.DxgkDdiControlEtwLogging = AdmissionDdiControlEtwLogging;
  initialization.DxgkDdiCreateDevice = AdmissionDdiCreateDevice;
  initialization.DxgkDdiDestroyDevice = AdmissionDdiDestroyDevice;
  initialization.DxgkDdiCreateAllocation = AdmissionDdiCreateAllocation;
  initialization.DxgkDdiDestroyAllocation = AdmissionDdiDestroyAllocation;
  initialization.DxgkDdiDescribeAllocation = AdmissionDdiDescribeAllocation;
  initialization.DxgkDdiGetStandardAllocationDriverData = AdmissionDdiGetStandardAllocationDriverData;
  initialization.DxgkDdiOpenAllocation = AdmissionDdiOpenAllocation;
  initialization.DxgkDdiCloseAllocation = AdmissionDdiCloseAllocation;
  initialization.DxgkDdiPatch = AdmissionDdiPatch;
  initialization.DxgkDdiSubmitCommand = AdmissionDdiSubmitCommand;
  initialization.DxgkDdiBuildPagingBuffer = AdmissionDdiBuildPagingBuffer;
  initialization.DxgkDdiPreemptCommand = AdmissionDdiPreemptCommand;
  initialization.DxgkDdiRender = AdmissionDdiRender;
  initialization.DxgkDdiPresent = AdmissionDdiPresent;
  initialization.DxgkDdiCreateOverlay = AdmissionDdiCreateOverlay;
  initialization.DxgkDdiUpdateOverlay = AdmissionDdiUpdateOverlay;
  initialization.DxgkDdiFlipOverlay = AdmissionDdiFlipOverlay;
  initialization.DxgkDdiDestroyOverlay = AdmissionDdiDestroyOverlay;
  initialization.DxgkDdiResetFromTimeout = AdmissionDdiResetFromTimeout;
  initialization.DxgkDdiRestartFromTimeout = AdmissionDdiRestartFromTimeout;
  initialization.DxgkDdiEscape = AdmissionDdiEscape;
  initialization.DxgkDdiCollectDbgInfo = AdmissionDdiCollectDbgInfo;
  initialization.DxgkDdiQueryCurrentFence = AdmissionDdiQueryCurrentFence;
  initialization.DxgkDdiControlInterrupt = AdmissionDdiControlInterrupt;
  initialization.DxgkDdiCreateContext = AdmissionDdiCreateContext;
  initialization.DxgkDdiDestroyContext = AdmissionDdiDestroyContext;
  initialization.DxgkDdiRenderKm = AdmissionDdiRenderKm;
  /* Windows calls it for the GDI commands of a virtual-addressed context,
   * and those only exist while SupportKernelModeCommandBuffer is reported. */
  initialization.DxgkDdiRenderGdi = AdmissionDdiRenderGdi;
  initialization.DxgkDdiQueryDependentEngineGroup = AdmissionDdiQueryDependentEngineGroup;
  initialization.DxgkDdiQueryEngineStatus = AdmissionDdiQueryEngineStatus;
  initialization.DxgkDdiResetEngine = AdmissionDdiResetEngine;
  initialization.DxgkDdiCancelCommand = AdmissionDdiCancelCommand;
  initialization.DxgkDdiSetPowerComponentFState = AdmissionDdiSetPowerComponentFState;
  initialization.DxgkDdiPowerRuntimeControlRequest = AdmissionDdiPowerRuntimeControlRequest;
  initialization.DxgkDdiGetNodeMetadata = AdmissionDdiGetNodeMetadata;
  initialization.DxgkDdiSubmitCommandVirtual = AdmissionDdiSubmitCommandVirtual;
  initialization.DxgkDdiCreateProcess = AdmissionDdiCreateProcess;
  initialization.DxgkDdiDestroyProcess = AdmissionDdiDestroyProcess;
  initialization.DxgkDdiCalibrateGpuClock = AdmissionDdiCalibrateGpuClock;
  initialization.DxgkDdiSetStablePowerState = AdmissionDdiSetStablePowerState;
#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  initialization.DxgkDdiSetRootPageTable = AdmissionDdiSetRootPageTable;
#endif

#if defined(APPLE_AGX_GPUVA_G3_QUALIFICATION)
  AdmissionInstallStatusReceipts(&initialization);
#endif
#ifdef APPLE_AGX_NATIVE_STAGING
  /* Mapping is optional when Windows refuses process notification setup. */
  (void)AdmissionNativeStagingInitialize();
#endif
  AdmissionBugcheckDisplayRegister(RegistryPath, &initialization);
  AdmissionDisplayExtRegister(DriverObject, RegistryPath, &initialization);
  AdmissionRememberDriverObject(DriverObject);
  AdmissionRememberServicePath(RegistryPath);
  status = DxgkInitialize(DriverObject, RegistryPath, &initialization);
#ifdef APPLE_AGX_NATIVE_STAGING
  if (!NT_SUCCESS(status)) AdmissionNativeStagingUninitialize();
#endif
  AdmissionRecordService(RegistryPath, L"Wom1CleanDxgkInitializeStatus", (ULONG)status);
  return status;
}
