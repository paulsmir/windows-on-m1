#include "apple_agx_platform_provider.h"

#include "j313_agx_g2.generated.h"

#define PLATFORM_NULL ((void *)0)

static void AppleAgxPlatformZero(void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  unsigned char *cursor = (unsigned char *)Address;
  APPLE_AGX_BACKEND_U32 index;
  for (index = 0u; index < Bytes; ++index)
    cursor[index] = 0u;
}

static void AppleAgxPlatformCopy(unsigned char *Destination,
                                 const unsigned char *Source,
                                 APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_BACKEND_U32 index;
  for (index = 0u; index < Bytes; ++index)
    Destination[index] = Source[index];
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformObjectValid(
    const APPLE_AGX_MEMORY_OBJECT *Object, APPLE_AGX_BACKEND_U64 MinimumBytes) {
  return Object != PLATFORM_NULL && Object->CpuAddress != PLATFORM_NULL &&
         Object->DeviceAddress != 0ULL && Object->Length >= MinimumBytes &&
         Object->State >= AppleAgxMemoryPrepared
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformProviderBindChannels(
    const APPLE_AGX_CHANNEL_MEMORY_OWNER *ChannelMemory,
    APPLE_AGX_PLATFORM_CHANNEL_BINDINGS *Bindings) {
  const APPLE_AGX_MEMORY_OBJECT *ta_state;
  const APPLE_AGX_MEMORY_OBJECT *ta_ring;
  const APPLE_AGX_MEMORY_OBJECT *d3_state;
  const APPLE_AGX_MEMORY_OBJECT *d3_ring;
  const APPLE_AGX_MEMORY_OBJECT *event_state;
  const APPLE_AGX_MEMORY_OBJECT *event_ring;

  if (ChannelMemory == PLATFORM_NULL || Bindings == PLATFORM_NULL ||
      !ChannelMemory->Initialized || !ChannelMemory->Built ||
      ChannelMemory->ObjectCount != APPLE_AGX_CHANNEL_MEMORY_OBJECT_COUNT)
    return APPLE_AGX_BACKEND_FALSE;

  ta_state = &ChannelMemory->Objects[
      AppleAgxChannelMemoryCommandStateBase +
      APPLE_AGX_PLATFORM_TA_CHANNEL_INDEX];
  ta_ring = &ChannelMemory->Objects[
      AppleAgxChannelMemoryCommandRingBase +
      APPLE_AGX_PLATFORM_TA_CHANNEL_INDEX];
  d3_state = &ChannelMemory->Objects[
      AppleAgxChannelMemoryCommandStateBase +
      APPLE_AGX_PLATFORM_D3_CHANNEL_INDEX];
  d3_ring = &ChannelMemory->Objects[
      AppleAgxChannelMemoryCommandRingBase +
      APPLE_AGX_PLATFORM_D3_CHANNEL_INDEX];
  event_state =
      &ChannelMemory->Objects[AppleAgxChannelMemoryEventState];
  event_ring = &ChannelMemory->Objects[AppleAgxChannelMemoryEventRing];

  if (!AppleAgxPlatformObjectValid(
          ta_state, J313_AGX_G2_CHANNEL_STATE_STRIDE) ||
      !AppleAgxPlatformObjectValid(
          ta_ring, J313_AGX_G2_CMD_QUEUE_RING_SIZE) ||
      !AppleAgxPlatformObjectValid(
          d3_state, J313_AGX_G2_CHANNEL_STATE_STRIDE) ||
      !AppleAgxPlatformObjectValid(
          d3_ring, J313_AGX_G2_CMD_QUEUE_RING_SIZE) ||
      !AppleAgxPlatformObjectValid(
          event_state, J313_AGX_G2_CHANNEL_STATE_STRIDE) ||
      !AppleAgxPlatformObjectValid(
          event_ring, J313_AGX_G2_EVENT_RING_SIZE))
    return APPLE_AGX_BACKEND_FALSE;

  AppleAgxPlatformZero(Bindings,
                       (APPLE_AGX_BACKEND_U32)sizeof(*Bindings));
  Bindings->Ta.StateCpuAddress = ta_state->CpuAddress;
  Bindings->Ta.RingCpuAddress = ta_ring->CpuAddress;
  Bindings->Ta.StateGpuAddress = ta_state->DeviceAddress;
  Bindings->Ta.RingGpuAddress = ta_ring->DeviceAddress;
  Bindings->Ta.Doorbell = APPLE_AGX_PLATFORM_TA_DOORBELL;
  Bindings->D3.StateCpuAddress = d3_state->CpuAddress;
  Bindings->D3.RingCpuAddress = d3_ring->CpuAddress;
  Bindings->D3.StateGpuAddress = d3_state->DeviceAddress;
  Bindings->D3.RingGpuAddress = d3_ring->DeviceAddress;
  Bindings->D3.Doorbell = APPLE_AGX_PLATFORM_D3_DOORBELL;
  Bindings->Event.StateCpuAddress = event_state->CpuAddress;
  Bindings->Event.RingCpuAddress = event_ring->CpuAddress;
  Bindings->Event.StateGpuAddress = event_state->DeviceAddress;
  Bindings->Event.RingGpuAddress = event_ring->DeviceAddress;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformTransportValid(
    const APPLE_AGX_PLATFORM_TRANSPORT_IO *Io) {
  return Io != PLATFORM_NULL && Io->Context != PLATFORM_NULL &&
         Io->FlushForDevice != PLATFORM_NULL &&
         Io->FlushForCpu != PLATFORM_NULL &&
         Io->MemoryBarrier != PLATFORM_NULL &&
         Io->PublishU32 != PLATFORM_NULL && Io->ReadU32 != PLATFORM_NULL &&
         Io->RingDoorbell != PLATFORM_NULL && Io->Quiesce != PLATFORM_NULL
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformProviderPublishRun(
    const APPLE_AGX_PLATFORM_CHANNEL_BINDINGS *Bindings,
    const APPLE_AGX_PLATFORM_TRANSPORT_IO *Io,
    APPLE_AGX_G13_QUEUE_TYPE QueueType,
    const unsigned char Message[APPLE_AGX_G13_RUN_MESSAGE_SIZE]) {
  const APPLE_AGX_PLATFORM_TX_CHANNEL_BINDING *binding;
  volatile APPLE_AGX_BACKEND_U32 *read_pointer;
  volatile APPLE_AGX_BACKEND_U32 *write_pointer;
  APPLE_AGX_BACKEND_U32 read;
  APPLE_AGX_BACKEND_U32 write;
  APPLE_AGX_BACKEND_U32 next;
  unsigned char *destination;

  if (Bindings == PLATFORM_NULL || Message == PLATFORM_NULL ||
      !AppleAgxPlatformTransportValid(Io))
    return APPLE_AGX_BACKEND_FALSE;
  if (QueueType == AppleAgxG13QueueTa)
    binding = &Bindings->Ta;
  else if (QueueType == AppleAgxG13Queue3d)
    binding = &Bindings->D3;
  else
    return APPLE_AGX_BACKEND_FALSE;
  if (binding->StateCpuAddress == PLATFORM_NULL ||
      binding->RingCpuAddress == PLATFORM_NULL)
    return APPLE_AGX_BACKEND_FALSE;

  if (!Io->FlushForCpu(Io->Context, binding->StateCpuAddress,
                       J313_AGX_G2_CHANNEL_STATE_STRIDE))
    return APPLE_AGX_BACKEND_FALSE;
  Io->MemoryBarrier(Io->Context);
  read_pointer = (volatile APPLE_AGX_BACKEND_U32 *)(
      binding->StateCpuAddress +
      APPLE_AGX_PLATFORM_CHANNEL_READ_POINTER_OFFSET);
  write_pointer = (volatile APPLE_AGX_BACKEND_U32 *)(
      binding->StateCpuAddress +
      APPLE_AGX_PLATFORM_CHANNEL_WRITE_POINTER_OFFSET);
  read = Io->ReadU32(Io->Context, read_pointer);
  write = Io->ReadU32(Io->Context, write_pointer);
  if (read >= APPLE_AGX_PLATFORM_COMMAND_RING_ENTRY_COUNT ||
      write >= APPLE_AGX_PLATFORM_COMMAND_RING_ENTRY_COUNT)
    return APPLE_AGX_BACKEND_FALSE;
  next = (write + 1u) % APPLE_AGX_PLATFORM_COMMAND_RING_ENTRY_COUNT;
  if (next == read)
    return APPLE_AGX_BACKEND_FALSE;

  destination = binding->RingCpuAddress +
                write * APPLE_AGX_G13_RUN_MESSAGE_SIZE;
  AppleAgxPlatformCopy(destination, Message,
                       APPLE_AGX_G13_RUN_MESSAGE_SIZE);
  if (!Io->FlushForDevice(Io->Context, destination,
                          APPLE_AGX_G13_RUN_MESSAGE_SIZE))
    return APPLE_AGX_BACKEND_FALSE;
  Io->MemoryBarrier(Io->Context);
  if (!Io->PublishU32(Io->Context, write_pointer, next))
    return APPLE_AGX_BACKEND_FALSE;
  Io->MemoryBarrier(Io->Context);
  return Io->RingDoorbell(Io->Context, binding->Doorbell);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformCallerQueueIoValid(
    const APPLE_AGX_G13_QUEUE_RUNTIME_IO *Io) {
  return Io != PLATFORM_NULL && Io->Context != PLATFORM_NULL &&
         Io->FlushForDevice != PLATFORM_NULL &&
         Io->MemoryBarrier != PLATFORM_NULL &&
         Io->PublishU32 != PLATFORM_NULL && Io->ReadU32 != PLATFORM_NULL &&
         Io->Quiesce != PLATFORM_NULL
             ? APPLE_AGX_BACKEND_TRUE
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformQueueFlushForDevice(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  return provider != PLATFORM_NULL && provider->BindingReady
             ? provider->CallerQueueRuntimeIo.FlushForDevice(
                   provider->CallerQueueRuntimeIo.Context, Address, Bytes)
             : APPLE_AGX_BACKEND_FALSE;
}

static void AppleAgxPlatformQueueMemoryBarrier(void *Context) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  if (provider != PLATFORM_NULL && provider->BindingReady)
    provider->CallerQueueRuntimeIo.MemoryBarrier(
        provider->CallerQueueRuntimeIo.Context);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformQueuePublishU32(
    void *Context, volatile APPLE_AGX_BACKEND_U32 *Address,
    APPLE_AGX_BACKEND_U32 Value) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  return provider != PLATFORM_NULL && provider->BindingReady
             ? provider->CallerQueueRuntimeIo.PublishU32(
                   provider->CallerQueueRuntimeIo.Context, Address, Value)
             : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_BACKEND_U32 AppleAgxPlatformQueueReadU32(
    void *Context, const volatile APPLE_AGX_BACKEND_U32 *Address) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  return provider != PLATFORM_NULL && provider->BindingReady
             ? provider->CallerQueueRuntimeIo.ReadU32(
                   provider->CallerQueueRuntimeIo.Context, Address)
             : 0u;
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformQueueSendRunMessage(
    void *Context, APPLE_AGX_BACKEND_U32 QueueType,
    const unsigned char Message[APPLE_AGX_G13_RUN_MESSAGE_SIZE]) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  if (provider == PLATFORM_NULL || !provider->BindingReady)
    return APPLE_AGX_BACKEND_FALSE;
  return AppleAgxPlatformProviderPublishRun(
      &provider->Channels, &provider->Transport,
      (APPLE_AGX_G13_QUEUE_TYPE)QueueType, Message);
}

static APPLE_AGX_BACKEND_BOOL AppleAgxPlatformQueueQuiesce(
    void *Context, APPLE_AGX_BACKEND_U32 Fence) {
  APPLE_AGX_PLATFORM_PROVIDER *provider = Context;
  return provider != PLATFORM_NULL && provider->BindingReady
             ? provider->CallerQueueRuntimeIo.Quiesce(
                   provider->CallerQueueRuntimeIo.Context, Fence)
             : APPLE_AGX_BACKEND_FALSE;
}

static void AppleAgxPlatformProviderReset(
    APPLE_AGX_PLATFORM_PROVIDER *Provider, APPLE_AGX_BACKEND_BOOL ReleasePair) {
  if (Provider == PLATFORM_NULL)
    return;
  if (ReleasePair && Provider->EventPair.Lease != 0u)
    (void)AppleAgxEventAllocatorReleasePair(&Provider->EventAllocator,
                                            &Provider->EventPair);
  AppleAgxPlatformZero(Provider,
                       (APPLE_AGX_BACKEND_U32)sizeof(*Provider));
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformProviderInitialize(
    APPLE_AGX_PLATFORM_PROVIDER *Provider,
    const APPLE_AGX_PLATFORM_PROVIDER_CONFIG *Config,
    APPLE_AGX_BACKEND_IO *Io) {
  APPLE_AGX_G13_QUEUE_RUNTIME_CONFIG queue_config;
  APPLE_AGX_G13_QUEUE_RUNTIME_IO queue_io;
  APPLE_AGX_BACKEND_IO queue_backend_io;
  APPLE_AGX_PLATFORM_COMPOSER_CONFIG composer_config;

  if (Provider == PLATFORM_NULL || Config == PLATFORM_NULL ||
      Io == PLATFORM_NULL || Provider->Initialized ||
      Config->Firmware == PLATFORM_NULL || Config->Render == PLATFORM_NULL ||
      Config->Runtime == PLATFORM_NULL ||
      !AppleAgxPlatformTransportValid(&Config->Transport) ||
      !AppleAgxPlatformCallerQueueIoValid(&Config->QueueRuntimeIo) ||
      Config->QueueProviderIo.Context == PLATFORM_NULL ||
      Config->QueueProviderIo.BuildSubmission == PLATFORM_NULL)
    return APPLE_AGX_BACKEND_FALSE;

  AppleAgxPlatformZero(Io, (APPLE_AGX_BACKEND_U32)sizeof(*Io));
  AppleAgxPlatformZero(Provider,
                       (APPLE_AGX_BACKEND_U32)sizeof(*Provider));
  if (!AppleAgxPlatformProviderBindChannels(Config->ChannelMemory,
                                            &Provider->Channels))
    return APPLE_AGX_BACKEND_FALSE;
  Provider->Transport = Config->Transport;
  Provider->CallerQueueRuntimeIo = Config->QueueRuntimeIo;
  Provider->Runtime = Config->Runtime;
  Provider->BindingReady = APPLE_AGX_BACKEND_TRUE;

  if (!AppleAgxEventAllocatorInitialize(&Provider->EventAllocator) ||
      !AppleAgxEventAllocatorReservePair(&Provider->EventAllocator,
                                         &Provider->EventPair)) {
    AppleAgxPlatformProviderReset(Provider, APPLE_AGX_BACKEND_FALSE);
    return APPLE_AGX_BACKEND_FALSE;
  }

  queue_config = Config->QueueConfig;
  queue_config.Ta.EventNumber = Provider->EventPair.Ta;
  queue_config.D3.EventNumber = Provider->EventPair.D3;
  AppleAgxPlatformZero(&queue_io,
                       (APPLE_AGX_BACKEND_U32)sizeof(queue_io));
  queue_io.Context = Provider;
  queue_io.FlushForDevice = AppleAgxPlatformQueueFlushForDevice;
  queue_io.MemoryBarrier = AppleAgxPlatformQueueMemoryBarrier;
  queue_io.PublishU32 = AppleAgxPlatformQueuePublishU32;
  queue_io.ReadU32 = AppleAgxPlatformQueueReadU32;
  queue_io.SendRunMessage = AppleAgxPlatformQueueSendRunMessage;
  queue_io.Quiesce = AppleAgxPlatformQueueQuiesce;
  if (!AppleAgxG13QueueProviderInitialize(
          &Provider->QueueProvider, &queue_config, &queue_io,
          &Config->QueueProviderIo)) {
    AppleAgxPlatformProviderReset(Provider, APPLE_AGX_BACKEND_TRUE);
    return APPLE_AGX_BACKEND_FALSE;
  }

  AppleAgxPlatformZero(&queue_backend_io,
                       (APPLE_AGX_BACKEND_U32)sizeof(queue_backend_io));
  queue_backend_io.Context = &Provider->QueueProvider;
  if (!AppleAgxG13QueueProviderInstall(&queue_backend_io)) {
    AppleAgxPlatformProviderReset(Provider, APPLE_AGX_BACKEND_TRUE);
    return APPLE_AGX_BACKEND_FALSE;
  }

  AppleAgxPlatformZero(&composer_config,
                       (APPLE_AGX_BACKEND_U32)sizeof(composer_config));
  composer_config.Firmware = Config->Firmware;
  composer_config.Render = Config->Render;
  composer_config.Queues = &queue_backend_io;
  composer_config.QueueProvider = &Provider->QueueProvider;
  composer_config.Runtime = Config->Runtime;
  if (!AppleAgxPlatformComposerInitialize(&Provider->Composer,
                                          &composer_config, Io)) {
    AppleAgxPlatformProviderReset(Provider, APPLE_AGX_BACKEND_TRUE);
    AppleAgxPlatformZero(Io, (APPLE_AGX_BACKEND_U32)sizeof(*Io));
    return APPLE_AGX_BACKEND_FALSE;
  }
  Provider->Initialized = APPLE_AGX_BACKEND_TRUE;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformProviderDrainEvents(
    APPLE_AGX_PLATFORM_PROVIDER *Provider,
    APPLE_AGX_BACKEND_U32 MaxMessages,
    APPLE_AGX_BACKEND_U32 *DrainedMessages,
    APPLE_AGX_BACKEND_U32 *CompletedFence) {
  APPLE_AGX_PLATFORM_RX_CHANNEL_BINDING *binding;
  volatile APPLE_AGX_BACKEND_U32 *read_pointer;
  volatile APPLE_AGX_BACKEND_U32 *write_pointer;
  APPLE_AGX_BACKEND_U32 read;
  APPLE_AGX_BACKEND_U32 write;
  APPLE_AGX_BACKEND_U32 drained;
  APPLE_AGX_BACKEND_U32 completed;

  if (DrainedMessages != PLATFORM_NULL)
    *DrainedMessages = 0u;
  if (CompletedFence != PLATFORM_NULL)
    *CompletedFence = 0u;
  if (Provider == PLATFORM_NULL || !Provider->Initialized ||
      MaxMessages == 0u || DrainedMessages == PLATFORM_NULL ||
      CompletedFence == PLATFORM_NULL ||
      !AppleAgxPlatformTransportValid(&Provider->Transport))
    return APPLE_AGX_BACKEND_FALSE;

  binding = &Provider->Channels.Event;
  if (binding->StateCpuAddress == PLATFORM_NULL ||
      binding->RingCpuAddress == PLATFORM_NULL ||
      !Provider->Transport.FlushForCpu(
          Provider->Transport.Context, binding->StateCpuAddress,
          J313_AGX_G2_CHANNEL_STATE_STRIDE))
    return APPLE_AGX_BACKEND_FALSE;
  Provider->Transport.MemoryBarrier(Provider->Transport.Context);
  read_pointer = (volatile APPLE_AGX_BACKEND_U32 *)(
      binding->StateCpuAddress +
      APPLE_AGX_PLATFORM_CHANNEL_READ_POINTER_OFFSET);
  write_pointer = (volatile APPLE_AGX_BACKEND_U32 *)(
      binding->StateCpuAddress +
      APPLE_AGX_PLATFORM_CHANNEL_WRITE_POINTER_OFFSET);
  read = Provider->Transport.ReadU32(Provider->Transport.Context,
                                    read_pointer);
  write = Provider->Transport.ReadU32(Provider->Transport.Context,
                                     write_pointer);
  if (read >= APPLE_AGX_PLATFORM_EVENT_RING_ENTRY_COUNT ||
      write >= APPLE_AGX_PLATFORM_EVENT_RING_ENTRY_COUNT)
    return APPLE_AGX_BACKEND_FALSE;

  drained = 0u;
  completed = 0u;
  while (read != write && drained < MaxMessages) {
    unsigned char *message =
        binding->RingCpuAddress + read * APPLE_AGX_G13_EVENT_MESSAGE_SIZE;
    APPLE_AGX_BACKEND_U32 message_fence = 0u;
    if (!Provider->Transport.FlushForCpu(
            Provider->Transport.Context, message,
            APPLE_AGX_G13_EVENT_MESSAGE_SIZE))
      return APPLE_AGX_BACKEND_FALSE;
    Provider->Transport.MemoryBarrier(Provider->Transport.Context);
    if (!AppleAgxPlatformComposerIngestEvent(
            &Provider->Composer, message, APPLE_AGX_G13_EVENT_MESSAGE_SIZE,
            &message_fence)) {
      *DrainedMessages = drained;
      *CompletedFence = completed;
      return APPLE_AGX_BACKEND_FALSE;
    }

    read = (read + 1u) % APPLE_AGX_PLATFORM_EVENT_RING_ENTRY_COUNT;
    if (!Provider->Transport.PublishU32(Provider->Transport.Context,
                                        read_pointer, read)) {
      *DrainedMessages = drained;
      *CompletedFence = completed;
      return APPLE_AGX_BACKEND_FALSE;
    }
    Provider->Transport.MemoryBarrier(Provider->Transport.Context);
    ++drained;
    if (message_fence != 0u)
      completed = message_fence;
  }
  *DrainedMessages = drained;
  *CompletedFence = completed;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformProviderDestroy(
    APPLE_AGX_PLATFORM_PROVIDER *Provider) {
  if (Provider == PLATFORM_NULL || !Provider->Initialized ||
      Provider->QueueProvider.Phase != AppleAgxG13QueueProviderInitialized ||
      !AppleAgxEventAllocatorReleasePair(&Provider->EventAllocator,
                                         &Provider->EventPair))
    return APPLE_AGX_BACKEND_FALSE;
  AppleAgxPlatformProviderReset(Provider, APPLE_AGX_BACKEND_FALSE);
  return APPLE_AGX_BACKEND_TRUE;
}

#undef PLATFORM_NULL
