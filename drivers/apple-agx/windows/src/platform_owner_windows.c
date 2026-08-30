#include "apple_agx_driver.h"

#define APPLE_AGX_FIRMWARE_INITDATA_ADDRESS_MASK ((1ULL << 44u) - 1ULL)
#define APPLE_AGX_PLATFORM_OWNER_STOP_TIMEOUT_MS 5000ULL

static BOOLEAN AppleAgxWindowsPlatformFirmwareOpsValid(
    const APPLE_AGX_WINDOWS_PLATFORM_FIRMWARE_OPS *Config) {
  return Config != NULL && Config->Context == NULL &&
         Config->IsPassiveLevel != NULL && Config->NowMs != NULL &&
         Config->PowerOn != NULL && Config->PowerOff != NULL &&
         Config->BootAsc != NULL && Config->StopAsc != NULL &&
         Config->StartEndpoint != NULL && Config->StopEndpoint != NULL &&
         Config->SendInitdata != NULL &&
         Config->SendDeviceControlInit != NULL &&
         Config->UpdateIdleTimestamp != NULL;
}

static BOOLEAN AppleAgxWindowsPlatformTransportOpsValid(
    const APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS *Config) {
  return Config != NULL && Config->Context == NULL &&
         Config->FlushForDevice != NULL && Config->FlushForCpu != NULL &&
         Config->RingDoorbell != NULL && Config->Quiesce != NULL;
}

static BOOLEAN AppleAgxWindowsHandoffRangeValid(
    const APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner, ULONG Offset,
    ULONG Width) {
  return Owner != NULL && Owner->HandoffBase != NULL && Width != 0u &&
         Offset <= (ULONG)J313_AGX_G2_HANDOFF_SIZE &&
         Width <= (ULONG)J313_AGX_G2_HANDOFF_SIZE - Offset;
}

static unsigned char AppleAgxWindowsHandoffRead8(
    void *Context, unsigned int Offset, unsigned char *Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (Value == NULL || !AppleAgxWindowsHandoffRangeValid(owner, Offset, 1u))
    return 0u;
  *Value = READ_REGISTER_UCHAR(owner->HandoffBase + Offset);
  return 1u;
}

static unsigned char AppleAgxWindowsHandoffRead32(
    void *Context, unsigned int Offset, unsigned int *Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (Value == NULL || (Offset & 3u) != 0u ||
      !AppleAgxWindowsHandoffRangeValid(owner, Offset, sizeof(ULONG)))
    return 0u;
  *Value = READ_REGISTER_ULONG(
      (volatile ULONG *)(owner->HandoffBase + Offset));
  return 1u;
}

static unsigned char AppleAgxWindowsHandoffRead64(
    void *Context, unsigned int Offset, unsigned long long *Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (Value == NULL || (Offset & 7u) != 0u ||
      !AppleAgxWindowsHandoffRangeValid(owner, Offset, sizeof(ULONG64)))
    return 0u;
  *Value = READ_REGISTER_ULONG64(
      (volatile ULONG64 *)(owner->HandoffBase + Offset));
  return 1u;
}

static unsigned char AppleAgxWindowsHandoffWrite8(
    void *Context, unsigned int Offset, unsigned char Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (!AppleAgxWindowsHandoffRangeValid(owner, Offset, 1u))
    return 0u;
  WRITE_REGISTER_UCHAR(owner->HandoffBase + Offset, Value);
  return 1u;
}

static unsigned char AppleAgxWindowsHandoffWrite32(
    void *Context, unsigned int Offset, unsigned int Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if ((Offset & 3u) != 0u ||
      !AppleAgxWindowsHandoffRangeValid(owner, Offset, sizeof(ULONG)))
    return 0u;
  WRITE_REGISTER_ULONG((volatile ULONG *)(owner->HandoffBase + Offset),
                       Value);
  return 1u;
}

static unsigned char AppleAgxWindowsHandoffWrite64(
    void *Context, unsigned int Offset, unsigned long long Value) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if ((Offset & 7u) != 0u ||
      !AppleAgxWindowsHandoffRangeValid(owner, Offset, sizeof(ULONG64)))
    return 0u;
  WRITE_REGISTER_ULONG64((volatile ULONG64 *)(owner->HandoffBase + Offset),
                         Value);
  return 1u;
}

static void AppleAgxWindowsHandoffBarrier(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  KeMemoryBarrier();
}

static void AppleAgxWindowsHandoffRelax(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  KeStallExecutionProcessor(10u);
}

static unsigned long long AppleAgxWindowsHandoffNow(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  return (unsigned long long)(KeQueryInterruptTime() / 10000ULL);
}

static unsigned char AppleAgxWindowsOwnerCreateFirmwareUat(
    void *Context, unsigned long long DeadlineMs,
    APPLE_AGX_UAT_TTBR_PAIR *Pair,
    unsigned long long *InitdataAddress) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  unsigned long long address;

  if (owner == NULL || Pair == NULL || InitdataAddress == NULL ||
      (owner->InitializedStages & AppleAgxPlatformOwnerStageInitdata) == 0u ||
      !owner->Initdata.Built || owner->Initdata.TtbrPair.Ttbr0 == 0ULL ||
      owner->Initdata.TtbrPair.Ttbr1 == 0ULL ||
      owner->Initdata.InitdataVirtualAddress == 0ULL ||
      owner->FirmwarePrimitives.NowMs(owner) >= DeadlineMs)
    return 0u;

  address = owner->Initdata.InitdataVirtualAddress &
      APPLE_AGX_FIRMWARE_INITDATA_ADDRESS_MASK;
  if (address == 0ULL)
    return 0u;
  *Pair = owner->Initdata.TtbrPair;
  *InitdataAddress = address;
  return 1u;
}

static unsigned char AppleAgxWindowsOwnerDestroyFirmwareUat(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (owner == NULL ||
      owner->FirmwarePrimitives.NowMs(owner) >= DeadlineMs ||
      owner->FirmwareUatPublication.Active != 0u)
    return 0u;
  return 1u;
}

static unsigned char AppleAgxWindowsOwnerPublishUatRoots(
    void *Context, const APPLE_AGX_UAT_TTBR_PAIR *Pair) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (owner == NULL || Pair == NULL ||
      Pair->Ttbr0 != owner->Initdata.TtbrPair.Ttbr0 ||
      Pair->Ttbr1 != owner->Initdata.TtbrPair.Ttbr1 ||
      owner->FirmwareUatPublication.Active != 0u)
    return 0u;
  return AppleAgxUatPublishJ313(
             &owner->Snapshot, Pair, &owner->UatPublicationIo,
             &owner->FirmwareUatPublication) ==
                 AppleAgxUatPublicationResultOk
             ? 1u
             : 0u;
}

static unsigned char AppleAgxWindowsOwnerUnpublishUatRoots(void *Context) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (owner == NULL)
    return 0u;
  if (owner->FirmwareUatPublication.Active == 0u)
    return 1u;
  return AppleAgxUatUnpublishJ313(&owner->UatPublicationIo,
                                  &owner->FirmwareUatPublication) ==
                 AppleAgxUatPublicationResultOk
             ? 1u
             : 0u;
}

static void AppleAgxWindowsOwnerInstallFirmwarePrimitives(
    APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner,
    const APPLE_AGX_WINDOWS_PLATFORM_FIRMWARE_OPS *Ops) {
  RtlZeroMemory(&Owner->FirmwarePrimitives,
                sizeof(Owner->FirmwarePrimitives));
  Owner->FirmwarePrimitives.Context = Owner;
  Owner->FirmwarePrimitives.IsPassiveLevel = Ops->IsPassiveLevel;
  Owner->FirmwarePrimitives.NowMs = Ops->NowMs;
  Owner->FirmwarePrimitives.PowerOn = Ops->PowerOn;
  Owner->FirmwarePrimitives.PowerOff = Ops->PowerOff;
  Owner->FirmwarePrimitives.CreateFirmwareUat =
      AppleAgxWindowsOwnerCreateFirmwareUat;
  Owner->FirmwarePrimitives.DestroyFirmwareUat =
      AppleAgxWindowsOwnerDestroyFirmwareUat;
  Owner->FirmwarePrimitives.BootAsc = Ops->BootAsc;
  Owner->FirmwarePrimitives.StopAsc = Ops->StopAsc;
  Owner->FirmwarePrimitives.StartEndpoint = Ops->StartEndpoint;
  Owner->FirmwarePrimitives.StopEndpoint = Ops->StopEndpoint;
  Owner->FirmwarePrimitives.PublishUatRoots =
      AppleAgxWindowsOwnerPublishUatRoots;
  Owner->FirmwarePrimitives.UnpublishUatRoots =
      AppleAgxWindowsOwnerUnpublishUatRoots;
  Owner->FirmwarePrimitives.SendInitdata = Ops->SendInitdata;
  Owner->FirmwarePrimitives.SendDeviceControlInit =
      Ops->SendDeviceControlInit;
  Owner->FirmwarePrimitives.UpdateIdleTimestamp = Ops->UpdateIdleTimestamp;
}

static NTSTATUS AppleAgxWindowsPlatformOwnerUnwind(
    APPLE_AGX_ADAPTER *Adapter, NTSTATUS Failure) {
  NTSTATUS cleanup;
  if (Adapter->PlatformOwner.InitializedStages == 0u) {
    RtlZeroMemory(&Adapter->PlatformOwner,
                  sizeof(Adapter->PlatformOwner));
    return Failure;
  }
  cleanup = AppleAgxWindowsPlatformOwnerDestroy(Adapter);
  return NT_SUCCESS(cleanup) ? Failure : cleanup;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsPlatformOwnerInitialize(
    APPLE_AGX_ADAPTER *Adapter,
    const APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG *Config) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner;
  APPLE_AGX_GFX_HANDOFF_REGION handoff_region;
  APPLE_AGX_RENDER_PROVIDER_CONFIG render_config;
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS transport_ops;
  APPLE_AGX_FIRMWARE_PROVIDER_RESULT firmware_result;
  APPLE_AGX_INITDATA_MEMORY_RESULT initdata_result;
  PVOID handoff_base = NULL;
  NTSTATUS status;

  if (Adapter == NULL || Config == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL || !Adapter->DxgkInterfaceValid ||
      Adapter->DxgkInterface.DeviceHandle == NULL ||
      Adapter->DxgkInterface.DxgkCbMapMemory == NULL ||
      Adapter->DxgkInterface.DxgkCbUnmapMemory == NULL ||
      Config->PowerBrokerAddress.QuadPart == 0 ||
      (ULONGLONG)Config->GpuRegionAddress.QuadPart != J313_AGX_G2_GPU_BASE ||
      (ULONGLONG)Config->HandoffRegionAddress.QuadPart !=
          J313_AGX_G2_HANDOFF_BASE ||
      Config->HandoffDeadlineMs == 0ULL ||
      Config->QueueTimeoutTicks == 0ULL ||
      !AppleAgxWindowsPlatformFirmwareOpsValid(&Config->Firmware) ||
      !AppleAgxWindowsPlatformTransportOpsValid(&Config->Transport) ||
      Adapter->GdiMemoryIo.AllocateContiguous == NULL ||
      Adapter->GdiMemoryIo.FreeContiguous == NULL ||
      !Adapter->RenderResidency.Initialized ||
      !AppleAgxBackendMemoryBridgeRootsValid(&Adapter->BackendMemory.Roots))
    return STATUS_NOT_SUPPORTED;

  owner = &Adapter->PlatformOwner;
  if (owner->InitializedStages != 0u)
    return STATUS_INVALID_DEVICE_STATE;
  if (Adapter->PlatformOwnerGeneration == ~0ULL)
    return STATUS_INTEGER_OVERFLOW;
  RtlZeroMemory(owner, sizeof(*owner));
  owner->Adapter = Adapter;
  owner->Interface = &Adapter->DxgkInterface;
  owner->Generation = ++Adapter->PlatformOwnerGeneration;
  owner->PowerBrokerAddress = Config->PowerBrokerAddress;
  owner->GpuRegionAddress = Config->GpuRegionAddress;
  owner->HandoffRegionAddress = Config->HandoffRegionAddress;
  owner->InitdataMemoryIo = Adapter->GdiMemoryIo;
  ExInitializeFastMutex(&owner->FirmwareMutex);

  status = AppleAgxReadConfigSnapshot(&Adapter->DxgkInterface,
                                      owner->PowerBrokerAddress,
                                      &owner->Snapshot);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageSnapshot;

  status = AppleAgxQualifyMmioMapping(&Adapter->DxgkInterface,
                                      &owner->SgxMapping);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageMmio;

  status = AppleAgxFirmwareTransportInitialize(
      owner->SgxMapping.AscBase, J313_AGX_G2_ASC_MMIO_SIZE,
      &owner->AscTransport, &owner->AscIo);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
  AppleAgxRtkitSessionInitialize(&owner->RtkitSession);
  AppleAgxAscIrqInboxInitialize(&owner->AscIrqInbox);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageAsc;

  status = Adapter->DxgkInterface.DxgkCbMapMemory(
      Adapter->DxgkInterface.DeviceHandle, owner->HandoffRegionAddress,
      (ULONG)J313_AGX_G2_HANDOFF_SIZE, FALSE, FALSE, MmNonCached,
      &handoff_base);
  if (!NT_SUCCESS(status) || handoff_base == NULL)
    return AppleAgxWindowsPlatformOwnerUnwind(
        Adapter, NT_SUCCESS(status) ? STATUS_NONE_MAPPED : status);
  owner->HandoffBase = (volatile UCHAR *)handoff_base;
  owner->InitializedStages |= AppleAgxPlatformOwnerStageHandoffMapped;

  RtlZeroMemory(&owner->HandoffIo, sizeof(owner->HandoffIo));
  owner->HandoffIo.Context = owner;
  owner->HandoffIo.Read8 = AppleAgxWindowsHandoffRead8;
  owner->HandoffIo.Read32 = AppleAgxWindowsHandoffRead32;
  owner->HandoffIo.Read64 = AppleAgxWindowsHandoffRead64;
  owner->HandoffIo.Write8 = AppleAgxWindowsHandoffWrite8;
  owner->HandoffIo.Write32 = AppleAgxWindowsHandoffWrite32;
  owner->HandoffIo.Write64 = AppleAgxWindowsHandoffWrite64;
  owner->HandoffIo.Barrier = AppleAgxWindowsHandoffBarrier;
  owner->HandoffIo.Relax = AppleAgxWindowsHandoffRelax;
  owner->HandoffIo.Now = AppleAgxWindowsHandoffNow;
  handoff_region.PhysicalBase =
      (unsigned long long)owner->HandoffRegionAddress.QuadPart;
  handoff_region.Length = (unsigned int)J313_AGX_G2_HANDOFF_SIZE;
  if (AppleAgxGfxHandoffBindJ313(&owner->Handoff, &handoff_region,
                                 &owner->HandoffIo) !=
          AppleAgxGfxHandoffResultOk ||
      AppleAgxGfxHandoffInitialize(&owner->Handoff,
                                   Config->HandoffDeadlineMs) !=
          AppleAgxGfxHandoffResultOk)
    return AppleAgxWindowsPlatformOwnerUnwind(
        Adapter, STATUS_DEVICE_PROTOCOL_ERROR);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageHandoffInitialized;

  initdata_result = AppleAgxInitdataMemoryBuild(
      &owner->Initdata, &owner->InitdataMemoryIo, &owner->Snapshot);
  if (initdata_result != AppleAgxInitdataMemoryResultOk)
    return AppleAgxWindowsPlatformOwnerUnwind(
        Adapter, initdata_result == AppleAgxInitdataMemoryResultAllocationFailed
                     ? STATUS_INSUFFICIENT_RESOURCES
                     : STATUS_DEVICE_CONFIGURATION_ERROR);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageInitdata;

  status = AppleAgxWindowsUatPublicationInitialize(
      &Adapter->DxgkInterface, &owner->UatPublication,
      &owner->UatPublicationIo);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageUatPublication;

  RtlZeroMemory(&render_config, sizeof(render_config));
  render_config.PreparedPool = &Adapter->GdiMemoryPool.Object;
  render_config.PreparedRoots = Adapter->BackendMemory.Roots;
  render_config.Initdata = &owner->Initdata;
  render_config.Snapshot = &owner->Snapshot;
  render_config.RenderRoots = &Adapter->RenderResidency.Roots;
  render_config.PublicationIo = &owner->UatPublicationIo;
  if (!AppleAgxRenderProviderInitialize(&owner->RenderProvider,
                                        &render_config) ||
      !AppleAgxRenderProviderInstallIo(&owner->RenderProvider,
                                       &owner->RenderIo))
    return AppleAgxWindowsPlatformOwnerUnwind(
        Adapter, STATUS_DEVICE_CONFIGURATION_ERROR);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageRender;

  transport_ops = Config->Transport;
  transport_ops.Context = owner;
  status = AppleAgxWindowsPlatformTransportInitialize(
      &owner->Initdata.ChannelMemory,
      &owner->Initdata.RenderSharedMemory, &transport_ops,
      &owner->Transport, &owner->TransportIo);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
  owner->QueueRuntimeIo.Context = owner->TransportIo.Context;
  owner->QueueRuntimeIo.FlushForDevice =
      owner->TransportIo.FlushForDevice;
  owner->QueueRuntimeIo.MemoryBarrier = owner->TransportIo.MemoryBarrier;
  owner->QueueRuntimeIo.PublishU32 = owner->TransportIo.PublishU32;
  owner->QueueRuntimeIo.ReadU32 = owner->TransportIo.ReadU32;
  owner->QueueRuntimeIo.Quiesce = owner->TransportIo.Quiesce;
  owner->InitializedStages |= AppleAgxPlatformOwnerStageTransport;

  AppleAgxWindowsOwnerInstallFirmwarePrimitives(owner, &Config->Firmware);
  firmware_result = AppleAgxFirmwareProviderInitialize(
      &owner->FirmwareProvider, &owner->FirmwarePrimitives,
      &owner->Handoff, &owner->FirmwareIo);
  if (firmware_result != AppleAgxFirmwareProviderResultOk)
    return AppleAgxWindowsPlatformOwnerUnwind(
        Adapter, STATUS_DEVICE_CONFIGURATION_ERROR);
  owner->InitializedStages |= AppleAgxPlatformOwnerStageFirmware;

  RtlZeroMemory(&owner->ProviderConfig, sizeof(owner->ProviderConfig));
  owner->ProviderConfig.ChannelMemory = &owner->Initdata.ChannelMemory;
  owner->ProviderConfig.Transport = owner->TransportIo;
  owner->ProviderConfig.Firmware = &owner->FirmwareIo;
  owner->ProviderConfig.Render = &owner->RenderIo;
  owner->ProviderConfig.RenderProvider = &owner->RenderProvider;
  owner->ProviderConfig.RenderSharedMemory =
      &owner->Initdata.RenderSharedMemory;
  owner->ProviderConfig.Runtime = &Adapter->BackendRuntime;
  owner->ProviderConfig.QueueConfig.TimeoutTicks =
      Config->QueueTimeoutTicks;
  owner->ProviderConfig.QueueRuntimeIo = owner->QueueRuntimeIo;
#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
  status = AppleAgxWindowsBackendConfigurePlatformProvider(
      Adapter, &owner->ProviderConfig);
  if (!NT_SUCCESS(status))
    return AppleAgxWindowsPlatformOwnerUnwind(Adapter, status);
#else
  return AppleAgxWindowsPlatformOwnerUnwind(Adapter,
                                            STATUS_NOT_SUPPORTED);
#endif
  owner->InitializedStages |= AppleAgxPlatformOwnerStageConfigured;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsPlatformOwnerDestroy(
    APPLE_AGX_ADAPTER *Adapter) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner;
  APPLE_AGX_FIRMWARE_PROVIDER_RESULT firmware_result;
  APPLE_AGX_RTKIT_SESSION_RESULT rtkit_result;
  unsigned long long deadline;
  NTSTATUS status;

  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  owner = &Adapter->PlatformOwner;
  if (owner->InitializedStages == 0u)
    return STATUS_SUCCESS;
  if (owner->Interface != &Adapter->DxgkInterface ||
      owner->Interface->DeviceHandle == NULL ||
      owner->Interface->DxgkCbUnmapMemory == NULL)
    return STATUS_INVALID_DEVICE_STATE;

  /*
   * Runtime stop owns queue quiescence.  A failed stop leaves either the
   * started receipt or a non-stopped phase behind; never release any object
   * borrowed by that runtime, and never erase the retryable owner state.
   */
  if (Adapter->BackendRuntimeStarted ||
      Adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeStopped)
    return STATUS_DEVICE_BUSY;

#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
  if (Adapter->BackendPlatformProviderConfigReady ||
      Adapter->BackendPlatformProvider.Initialized) {
    status = AppleAgxWindowsBackendReleasePlatformIo(Adapter);
    if (!NT_SUCCESS(status))
      return status;
  }
#else
  if (Adapter->BackendPlatformProviderConfigReady ||
      Adapter->BackendPlatformProvider.Initialized)
    return STATUS_INVALID_DEVICE_STATE;
#endif

  if ((owner->InitializedStages & AppleAgxPlatformOwnerStageFirmware) != 0u) {
    if (owner->FirmwareUatPublication.Active != 0u)
      return STATUS_INVALID_DEVICE_STATE;
    firmware_result =
        AppleAgxFirmwareProviderDestroy(&owner->FirmwareProvider);
    if (firmware_result != AppleAgxFirmwareProviderResultOk)
      return STATUS_DEVICE_HARDWARE_ERROR;
    owner->InitializedStages &= ~AppleAgxPlatformOwnerStageFirmware;
  }

  if (owner->RtkitSession.Running != APPLE_AGX_RTKIT_FALSE) {
    deadline = (unsigned long long)(KeQueryInterruptTime() / 10000ULL) +
               APPLE_AGX_PLATFORM_OWNER_STOP_TIMEOUT_MS;
    rtkit_result = AppleAgxRtkitSessionStop(
        &owner->RtkitSession, &owner->AscIo, deadline);
    if (rtkit_result != AppleAgxRtkitSessionResultOk)
      return STATUS_DEVICE_HARDWARE_ERROR;
  }

  if (owner->PowerSession.Base != NULL) {
    status = AppleAgxPowerSessionEnd(owner->Interface,
                                    &owner->PowerSession);
    if (!NT_SUCCESS(status))
      return status;
  }

  if (owner->Handoff.Locked != 0u &&
      AppleAgxGfxHandoffRelease(&owner->Handoff) !=
          AppleAgxGfxHandoffResultOk)
    return STATUS_DEVICE_HARDWARE_ERROR;

  if ((owner->InitializedStages & AppleAgxPlatformOwnerStageHandoffMapped) !=
      0u) {
    status = owner->Interface->DxgkCbUnmapMemory(
        owner->Interface->DeviceHandle, (PVOID)owner->HandoffBase);
    if (!NT_SUCCESS(status))
      return status;
    owner->HandoffBase = NULL;
    owner->InitializedStages &=
        ~(AppleAgxPlatformOwnerStageHandoffMapped |
          AppleAgxPlatformOwnerStageHandoffInitialized);
  }

  if ((owner->InitializedStages & AppleAgxPlatformOwnerStageMmio) != 0u) {
    status = AppleAgxReleaseMmioMapping(owner->Interface,
                                        &owner->SgxMapping);
    if (!NT_SUCCESS(status))
      return status;
    owner->InitializedStages &=
        ~(AppleAgxPlatformOwnerStageMmio | AppleAgxPlatformOwnerStageAsc);
  }

  if ((owner->InitializedStages & AppleAgxPlatformOwnerStageInitdata) != 0u) {
    if (AppleAgxInitdataMemoryDestroy(&owner->Initdata) !=
        AppleAgxInitdataMemoryResultOk)
      return STATUS_DEVICE_HARDWARE_ERROR;
    owner->InitializedStages &= ~AppleAgxPlatformOwnerStageInitdata;
  }

  RtlZeroMemory(owner, sizeof(*owner));
  return STATUS_SUCCESS;
}
