#include "apple_agx_driver.h"

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformFlushForDevice(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport == NULL || !transport->Initialized ||
      !AppleAgxPlatformTransportValidateFlushForDevice(
          &transport->Memory, Address, Bytes))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformFlushForCpu(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport == NULL || !transport->Initialized ||
      !AppleAgxPlatformTransportValidateFlushForCpu(
          &transport->Memory, Address, Bytes))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

static void AppleAgxWindowsPlatformMemoryBarrier(void *Context) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport != NULL && transport->Initialized)
    KeMemoryBarrier();
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformPublishU32(
    void *Context, volatile APPLE_AGX_BACKEND_U32 *Address,
    APPLE_AGX_BACKEND_U32 Value) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport == NULL || !transport->Initialized ||
      !AppleAgxPlatformTransportValidatePublishU32(
          &transport->Memory, Address))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  *Address = Value;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformReadU32(
    void *Context, const volatile APPLE_AGX_BACKEND_U32 *Address,
    APPLE_AGX_BACKEND_U32 *Value) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport == NULL || !transport->Initialized || Value == NULL ||
      !AppleAgxPlatformTransportValidateReadU32(
          &transport->Memory, Address))
    return APPLE_AGX_BACKEND_FALSE;
  KeMemoryBarrier();
  *Value = *Address;
  KeMemoryBarrier();
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformRingDoorbell(
    void *Context, APPLE_AGX_BACKEND_U32 Doorbell) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Doorbell);
  /* Requires the retained running RTKit endpoint owner. */
  return APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsPlatformQuiesce(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  UNREFERENCED_PARAMETER(Context);
  UNREFERENCED_PARAMETER(Fence);
  /* A pointer rebase is not proof that firmware stopped DMA. */
  return APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_U64 AppleAgxWindowsPlatformNowTicks(void *Context) {
  APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *transport = Context;
  if (transport == NULL || !transport->Initialized)
    return 0ULL;
  return (APPLE_AGX_BACKEND_U64)(KeQueryInterruptTime() / 10000ULL);
}

_Use_decl_annotations_ NTSTATUS AppleAgxWindowsPlatformTransportInitialize(
    const APPLE_AGX_CHANNEL_MEMORY_OWNER *Channels,
    const APPLE_AGX_RENDER_SHARED_MEMORY_OWNER *Render,
    APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT *Transport,
    APPLE_AGX_PLATFORM_TRANSPORT_IO *Io) {
  if (Channels == NULL || Render == NULL || Transport == NULL || Io == NULL ||
      !Channels->Initialized || !Channels->Built ||
      Channels->ObjectCount != APPLE_AGX_CHANNEL_MEMORY_OBJECT_COUNT ||
      !Render->Initialized || !Render->Built ||
      Render->ObjectCount != APPLE_AGX_RENDER_SHARED_MEMORY_OBJECT_COUNT)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(Transport, sizeof(*Transport));
  RtlZeroMemory(Io, sizeof(*Io));
  Transport->Memory.Channels = Channels;
  Transport->Memory.Render = Render;
  Transport->Initialized = TRUE;
  Io->Context = Transport;
  Io->FlushForDevice = AppleAgxWindowsPlatformFlushForDevice;
  Io->FlushForCpu = AppleAgxWindowsPlatformFlushForCpu;
  Io->MemoryBarrier = AppleAgxWindowsPlatformMemoryBarrier;
  Io->PublishU32 = AppleAgxWindowsPlatformPublishU32;
  Io->ReadU32 = AppleAgxWindowsPlatformReadU32;
  Io->RingDoorbell = AppleAgxWindowsPlatformRingDoorbell;
  Io->Quiesce = AppleAgxWindowsPlatformQuiesce;
  Io->NowTicks = AppleAgxWindowsPlatformNowTicks;
  return STATUS_SUCCESS;
}
