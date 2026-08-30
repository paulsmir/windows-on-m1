#include "apple_agx_driver.h"

#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)

/*
 * The platform-specific firmware, power, cache-maintenance and ASC transport
 * implementations are deliberately supplied by the caller.  This file owns
 * their adapter-lifetime composition; it does not synthesize missing
 * primitives or translate a missing implementation into success.
 */
_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBackendConfigurePlatformProvider(
    APPLE_AGX_ADAPTER *Adapter,
    const APPLE_AGX_PLATFORM_PROVIDER_CONFIG *Config) {
  if (Adapter == NULL || Config == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (Adapter->BackendRuntimeStarted ||
      Adapter->BackendPlatformProvider.Initialized ||
      Adapter->BackendPlatformProviderConfigReady)
    return STATUS_INVALID_DEVICE_STATE;
  if (Config->Runtime != &Adapter->BackendRuntime ||
      Config->ChannelMemory == NULL || Config->Firmware == NULL ||
      Config->Render == NULL || Config->RenderProvider == NULL ||
      Config->RenderSharedMemory == NULL ||
      Config->Transport.NowTicks == NULL)
    return STATUS_INVALID_PARAMETER;

  Adapter->BackendPlatformProviderConfig = *Config;
  Adapter->BackendPlatformProviderConfigReady = TRUE;
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBackendPopulatePlatformIo(
    APPLE_AGX_ADAPTER *Adapter, APPLE_AGX_BACKEND_IO *Io) {
  if (Adapter == NULL || Io == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (!Adapter->BackendPlatformProviderConfigReady ||
      Adapter->BackendPlatformProvider.Initialized ||
      Adapter->BackendPlatformProviderConfig.Runtime !=
          &Adapter->BackendRuntime)
    return STATUS_NOT_SUPPORTED;

  RtlZeroMemory(Io, sizeof(*Io));
  if (!AppleAgxPlatformProviderInitialize(
          &Adapter->BackendPlatformProvider,
          &Adapter->BackendPlatformProviderConfig, Io)) {
    RtlZeroMemory(Io, sizeof(*Io));
    return STATUS_NOT_SUPPORTED;
  }
  return STATUS_SUCCESS;
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsBackendReleasePlatformIo(
    APPLE_AGX_ADAPTER *Adapter) {
  if (Adapter == NULL)
    return STATUS_INVALID_PARAMETER;
  if (KeGetCurrentIrql() != PASSIVE_LEVEL)
    return STATUS_INVALID_DEVICE_STATE;
  if (Adapter->BackendRuntimeStarted ||
      Adapter->BackendRuntime.Phase != AppleAgxBackendRuntimeStopped)
    return STATUS_INVALID_DEVICE_STATE;
  if (Adapter->BackendPlatformProvider.Initialized &&
      !AppleAgxPlatformProviderDestroy(&Adapter->BackendPlatformProvider))
    return STATUS_DEVICE_HARDWARE_ERROR;
  RtlZeroMemory(&Adapter->BackendPlatformIo,
                sizeof(Adapter->BackendPlatformIo));
  RtlZeroMemory(&Adapter->BackendPlatformProviderConfig,
                sizeof(Adapter->BackendPlatformProviderConfig));
  Adapter->BackendPlatformProviderConfigReady = FALSE;
  return STATUS_SUCCESS;
}

#endif
