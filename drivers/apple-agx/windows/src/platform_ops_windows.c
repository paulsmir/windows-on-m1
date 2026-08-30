#include "apple_agx_driver.h"

#define APPLE_AGX_PLATFORM_HANDOFF_TIMEOUT_MS 500ULL
#define APPLE_AGX_PLATFORM_QUEUE_TIMEOUT_MS 500ULL
#define APPLE_AGX_PLATFORM_DC_POLL_STALL_US 50u

static unsigned char AppleAgxWindowsOwnerAtPassive(void *Context) {
  return (unsigned char)(Context != NULL &&
                         KeGetCurrentIrql() == PASSIVE_LEVEL);
}

static unsigned long long AppleAgxWindowsOwnerNowMs(void *Context) {
  UNREFERENCED_PARAMETER(Context);
  return (unsigned long long)(KeQueryInterruptTime() / 10000ULL);
}

static BOOLEAN AppleAgxWindowsOwnerBeforeDeadline(
    APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner,
    unsigned long long DeadlineMs) {
  return Owner != NULL && KeGetCurrentIrql() == PASSIVE_LEVEL &&
         AppleAgxWindowsOwnerNowMs(Owner) < DeadlineMs;
}

static unsigned char AppleAgxWindowsOwnerPowerOn(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  NTSTATUS status;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs))
    return 0u;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (owner->PowerSession.Base != NULL || owner->PowerSession.Powered) {
    status = STATUS_INVALID_DEVICE_STATE;
  } else {
    status = AppleAgxPowerSessionBegin(owner->Interface,
                                       owner->PowerBrokerAddress,
                                       &owner->PowerSession);
  }
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return (unsigned char)NT_SUCCESS(status);
}

static unsigned char AppleAgxWindowsOwnerPowerOff(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  NTSTATUS status;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs))
    return 0u;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (owner->PowerSession.Base == NULL) {
    status = STATUS_INVALID_DEVICE_STATE;
  } else {
    status = AppleAgxPowerSessionEnd(owner->Interface,
                                     &owner->PowerSession);
  }
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return (unsigned char)NT_SUCCESS(status);
}

static unsigned char AppleAgxWindowsOwnerBootAsc(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs))
    return 0u;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (owner->RtkitSession.Running != APPLE_AGX_RTKIT_FALSE) {
    result = AppleAgxRtkitSessionResultInvalidState;
  } else {
    result = AppleAgxRtkitSessionBoot(&owner->RtkitSession, &owner->AscIo,
                                      DeadlineMs);
  }
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return (unsigned char)(result == AppleAgxRtkitSessionResultOk);
}

static unsigned char AppleAgxWindowsOwnerStopAsc(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs))
    return 0u;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE) {
    result = AppleAgxRtkitSessionResultOk;
  } else {
    result = AppleAgxRtkitSessionStop(&owner->RtkitSession, &owner->AscIo,
                                      DeadlineMs);
  }
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return (unsigned char)(result == AppleAgxRtkitSessionResultOk ||
                         owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE);
}

static unsigned char AppleAgxWindowsOwnerEndpointValid(
    unsigned int Endpoint) {
  return (unsigned char)(Endpoint == J313_AGX_G2_FIRMWARE_ENDPOINT ||
                         Endpoint == J313_AGX_G2_DOORBELL_ENDPOINT);
}

static unsigned char AppleAgxWindowsOwnerSendManagement(
    APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner, unsigned long long Message,
    unsigned long long DeadlineMs) {
  APPLE_AGX_ASC_RESULT result;
  ExAcquireFastMutex(&Owner->FirmwareMutex);
  result = AppleAgxAscSend(&Owner->AscIo, Message, 0u, DeadlineMs);
  ExReleaseFastMutex(&Owner->FirmwareMutex);
  return (unsigned char)(result == AppleAgxAscResultOk);
}

static unsigned char AppleAgxWindowsOwnerStartEndpoint(
    void *Context, unsigned int Endpoint, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  unsigned long long message;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs) ||
      !AppleAgxWindowsOwnerEndpointValid(Endpoint) ||
      owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE)
    return 0u;
  message = AppleAgxRtkitStartEndpoint(Endpoint, 2u);
  return message != APPLE_AGX_RTKIT_INVALID_MESSAGE &&
         AppleAgxWindowsOwnerSendManagement(owner, message, DeadlineMs);
}

static unsigned char AppleAgxWindowsOwnerStopEndpoint(
    void *Context, unsigned int Endpoint, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  unsigned long long message;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs) ||
      !AppleAgxWindowsOwnerEndpointValid(Endpoint))
    return 0u;
  if (owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE)
    return (unsigned char)(owner->RtkitSession.StopPhase ==
                           AppleAgxRtkitStopComplete);
  message = AppleAgxRtkitStopEndpoint(Endpoint);
  return message != APPLE_AGX_RTKIT_INVALID_MESSAGE &&
         AppleAgxWindowsOwnerSendManagement(owner, message, DeadlineMs);
}

static unsigned char AppleAgxWindowsOwnerSendInitdata(
    void *Context, unsigned long long Address,
    unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  unsigned long long message;
  APPLE_AGX_ASC_RESULT result;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs) ||
      owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE)
    return 0u;
  message = AppleAgxRtkitInitdata(Address);
  if (message == APPLE_AGX_RTKIT_INVALID_MESSAGE)
    return 0u;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  result = AppleAgxAscSend(&owner->AscIo, message,
                           J313_AGX_G2_FIRMWARE_ENDPOINT, DeadlineMs);
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return (unsigned char)(result == AppleAgxAscResultOk);
}

static unsigned char AppleAgxWindowsOwnerWaitDeviceControl(
    APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner,
    const APPLE_AGX_DEVICE_CONTROL_PUBLICATION *Publication,
    unsigned long long DeadlineMs) {
  for (;;) {
    unsigned int polls = 0u;
    APPLE_AGX_DEVICE_CONTROL_RESULT result =
        AppleAgxDeviceControlWaitForReceiptG13V13_5(
            Publication, &Owner->TransportIo, 1u, &polls);
    if (result == AppleAgxDeviceControlResultOk)
      return 1u;
    if (result != AppleAgxDeviceControlResultReceiptTimedOut ||
        AppleAgxWindowsOwnerNowMs(Owner) >= DeadlineMs)
      return 0u;
    KeStallExecutionProcessor(APPLE_AGX_PLATFORM_DC_POLL_STALL_US);
  }
}

static unsigned char AppleAgxWindowsOwnerSendDeviceControlInit(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  APPLE_AGX_DEVICE_CONTROL_PUBLICATION publication;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs) ||
      AppleAgxDeviceControlPublishInitG13V13_5(
          &owner->Initdata.ChannelMemory, &owner->TransportIo,
          &publication) != AppleAgxDeviceControlResultOk)
    return 0u;
  return AppleAgxWindowsOwnerWaitDeviceControl(owner, &publication,
                                                DeadlineMs);
}

static unsigned char AppleAgxWindowsOwnerUpdateIdleTimestamp(
    void *Context, unsigned long long DeadlineMs) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  APPLE_AGX_DEVICE_CONTROL_PUBLICATION publication;
  if (!AppleAgxWindowsOwnerBeforeDeadline(owner, DeadlineMs) ||
      AppleAgxDeviceControlPublishUpdateIdleTimestampG13V13_5(
          &owner->Initdata.ChannelMemory, &owner->TransportIo,
          &publication) != AppleAgxDeviceControlResultOk)
    return 0u;
  return AppleAgxWindowsOwnerWaitDeviceControl(owner, &publication,
                                                DeadlineMs);
}

static BOOLEAN AppleAgxWindowsObjectContainsNonCachedRange(
    const APPLE_AGX_MEMORY_OBJECT *Object, const void *Address,
    APPLE_AGX_BACKEND_U32 Bytes) {
  ULONG_PTR base;
  ULONG_PTR value;
  SIZE_T offset;
  if (Object == NULL || Address == NULL || Bytes == 0u ||
      Object->CpuAddress == NULL || Object->Length == 0ULL ||
      !AppleAgxWindowsMemoryObjectIsNonCached(Object))
    return FALSE;
  base = (ULONG_PTR)Object->CpuAddress;
  value = (ULONG_PTR)Address;
  if (value < base)
    return FALSE;
  offset = (SIZE_T)(value - base);
  return offset <= Object->Length && Bytes <= Object->Length - offset;
}

static BOOLEAN AppleAgxWindowsOwnerContainsNonCachedRange(
    APPLE_AGX_WINDOWS_PLATFORM_OWNER *Owner, const void *Address,
    APPLE_AGX_BACKEND_U32 Bytes) {
  unsigned int index;
  for (index = 0u; index < Owner->Initdata.ChannelMemory.ObjectCount; ++index) {
    if (AppleAgxWindowsObjectContainsNonCachedRange(
            &Owner->Initdata.ChannelMemory.Objects[index], Address, Bytes))
      return TRUE;
  }
  for (index = 0u; index < Owner->Initdata.RenderSharedMemory.ObjectCount;
       ++index) {
    if (AppleAgxWindowsObjectContainsNonCachedRange(
            &Owner->Initdata.RenderSharedMemory.Objects[index], Address,
            Bytes))
      return TRUE;
  }
  return FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsOwnerFlushForDevice(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  if (owner == NULL ||
      !AppleAgxWindowsOwnerContainsNonCachedRange(owner, Address, Bytes))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsOwnerFlushForCpu(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  return AppleAgxWindowsOwnerFlushForDevice(Context, Address, Bytes);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsOwnerRingDoorbell(
    void *Context, APPLE_AGX_BACKEND_U32 Doorbell) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  unsigned long long deadline;
  unsigned long long message;
  APPLE_AGX_ASC_RESULT result;
  if (owner == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL ||
      owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE ||
      (owner->FirmwareProvider.State &
       APPLE_AGX_FIRMWARE_PROVIDER_DOORBELL_ENDPOINT) == 0u ||
      (Doorbell != APPLE_AGX_PLATFORM_TA_DOORBELL &&
       Doorbell != APPLE_AGX_PLATFORM_D3_DOORBELL &&
       Doorbell != APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL))
    return APPLE_AGX_BACKEND_FALSE;
  message = AppleAgxRtkitDoorbell(Doorbell);
  if (message == APPLE_AGX_RTKIT_INVALID_MESSAGE)
    return APPLE_AGX_BACKEND_FALSE;
  deadline = AppleAgxWindowsOwnerNowMs(owner);
  if (deadline > ~0ULL - J313_AGX_G2_INITDATA_TIMEOUT_MS)
    return APPLE_AGX_BACKEND_FALSE;
  deadline += J313_AGX_G2_INITDATA_TIMEOUT_MS;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  result = AppleAgxAscSend(&owner->AscIo, message,
                           J313_AGX_G2_DOORBELL_ENDPOINT, deadline);
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return result == AppleAgxAscResultOk ? APPLE_AGX_BACKEND_TRUE
                                       : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsOwnerQuiesce(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner = Context;
  APPLE_AGX_ADAPTER *adapter;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  unsigned long long deadline;
  APPLE_AGX_BACKEND_BOOL quiesced = APPLE_AGX_BACKEND_FALSE;

  if (owner == NULL || Fence == 0u ||
      KeGetCurrentIrql() != PASSIVE_LEVEL || owner->Adapter == NULL ||
      owner->Generation == 0ULL ||
      (owner->InitializedStages & AppleAgxPlatformOwnerStageConfigured) == 0u)
    return APPLE_AGX_BACKEND_FALSE;
  adapter = owner->Adapter;
  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (!adapter->BackendPlatformProvider.Initialized ||
      adapter->BackendPlatformProvider.QueueProvider.PendingFence != Fence ||
      adapter->BackendPlatformProvider.QueueProvider.Runtime.PendingFence !=
          Fence ||
      (owner->QuiesceFence != 0u && owner->QuiesceFence != Fence) ||
      (owner->QuiesceGeneration != 0ULL &&
       owner->QuiesceGeneration != owner->Generation))
    goto Exit;
  if (owner->Quiesced) {
    quiesced = APPLE_AGX_BACKEND_TRUE;
    goto Exit;
  }
  owner->QuiesceFence = Fence;
  owner->QuiesceGeneration = owner->Generation;
  deadline = AppleAgxWindowsOwnerNowMs(owner);
  if (deadline > ~0ULL - J313_AGX_G2_STOP_TIMEOUT_MS)
    goto Exit;
  deadline += J313_AGX_G2_STOP_TIMEOUT_MS;
  result = AppleAgxRtkitSessionStop(&owner->RtkitSession, &owner->AscIo,
                                    deadline);
  if (result == AppleAgxRtkitSessionResultOk) {
    owner->Quiesced = TRUE;
    quiesced = APPLE_AGX_BACKEND_TRUE;
  }

Exit:
  ExReleaseFastMutex(&owner->FirmwareMutex);
  return quiesced;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsPlatformOwnerPrepareRestart(
    APPLE_AGX_ADAPTER *Adapter) {
#if !defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)
  UNREFERENCED_PARAMETER(Adapter);
  return STATUS_NOT_SUPPORTED;
#else
  APPLE_AGX_WINDOWS_PLATFORM_OWNER *owner;
  if (Adapter == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  owner = &Adapter->PlatformOwner;
  if ((owner->InitializedStages & AppleAgxPlatformOwnerStageConfigured) == 0u ||
      owner->Adapter != Adapter || owner->Generation == 0ULL ||
      Adapter->BackendRuntimeStarted ||
      Adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeStopped ||
      Adapter->BackendPlatformProvider.Initialized ||
      Adapter->BackendPlatformProviderConfigReady)
    return STATUS_INVALID_DEVICE_STATE;

  ExAcquireFastMutex(&owner->FirmwareMutex);
  if (owner->RtkitSession.Running != APPLE_AGX_RTKIT_FALSE ||
      owner->PowerSession.Base != NULL) {
    ExReleaseFastMutex(&owner->FirmwareMutex);
    return STATUS_DEVICE_BUSY;
  }
  owner->Quiesced = FALSE;
  owner->QuiesceFence = 0u;
  owner->QuiesceGeneration = 0ULL;
  ExReleaseFastMutex(&owner->FirmwareMutex);

  return AppleAgxWindowsBackendConfigurePlatformProvider(
      Adapter, &owner->ProviderConfig);
#endif
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBuildPlatformOwnerConfig(
    APPLE_AGX_ADAPTER *Adapter, PCM_RESOURCE_LIST TranslatedResources,
    APPLE_AGX_WINDOWS_PLATFORM_OWNER_CONFIG *Config) {
  unsigned long long now;
  NTSTATUS status;
  if (Adapter == NULL || TranslatedResources == NULL || Config == NULL ||
      KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(Config, sizeof(*Config));
  status = AppleAgxGetPowerBrokerAddress(
      TranslatedResources, &Config->PowerBrokerAddress);
  if (NT_SUCCESS(status))
    status = AppleAgxGetGpuRegionAddress(TranslatedResources,
                                         &Config->GpuRegionAddress);
  if (NT_SUCCESS(status))
    status = AppleAgxGetHandoffRegionAddress(
        TranslatedResources, &Config->HandoffRegionAddress);
  if (!NT_SUCCESS(status))
    return status;

  Config->Firmware.Context = NULL;
  Config->Firmware.IsPassiveLevel = AppleAgxWindowsOwnerAtPassive;
  Config->Firmware.NowMs = AppleAgxWindowsOwnerNowMs;
  Config->Firmware.PowerOn = AppleAgxWindowsOwnerPowerOn;
  Config->Firmware.PowerOff = AppleAgxWindowsOwnerPowerOff;
  Config->Firmware.BootAsc = AppleAgxWindowsOwnerBootAsc;
  Config->Firmware.StopAsc = AppleAgxWindowsOwnerStopAsc;
  Config->Firmware.StartEndpoint = AppleAgxWindowsOwnerStartEndpoint;
  Config->Firmware.StopEndpoint = AppleAgxWindowsOwnerStopEndpoint;
  Config->Firmware.SendInitdata = AppleAgxWindowsOwnerSendInitdata;
  Config->Firmware.SendDeviceControlInit =
      AppleAgxWindowsOwnerSendDeviceControlInit;
  Config->Firmware.UpdateIdleTimestamp =
      AppleAgxWindowsOwnerUpdateIdleTimestamp;
  Config->Transport.Context = NULL;
  Config->Transport.FlushForDevice =
      AppleAgxWindowsOwnerFlushForDevice;
  Config->Transport.FlushForCpu = AppleAgxWindowsOwnerFlushForCpu;
  Config->Transport.RingDoorbell = AppleAgxWindowsOwnerRingDoorbell;
  Config->Transport.Quiesce = AppleAgxWindowsOwnerQuiesce;
  now = AppleAgxWindowsOwnerNowMs(Adapter);
  if (now > ~0ULL - APPLE_AGX_PLATFORM_HANDOFF_TIMEOUT_MS)
    return STATUS_INTEGER_OVERFLOW;
  Config->HandoffDeadlineMs =
      now + APPLE_AGX_PLATFORM_HANDOFF_TIMEOUT_MS;
  Config->QueueTimeoutTicks = APPLE_AGX_PLATFORM_QUEUE_TIMEOUT_MS;
  return STATUS_SUCCESS;
}
