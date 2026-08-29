#include "apple_agx_platform_provider.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct _FAKE_TRANSPORT {
  unsigned int FlushDeviceCalls;
  unsigned int FlushCpuCalls;
  unsigned int BarrierCalls;
  unsigned int PublishCalls;
  unsigned int DoorbellCalls;
  unsigned int LastDoorbell;
} FAKE_TRANSPORT;

typedef struct _FAKE_COMPONENTS {
  unsigned int QueueInitializeCalls;
  unsigned int QueueInstallCalls;
  unsigned int ComposerInitializeCalls;
  unsigned int IngestCalls;
  unsigned int FailIngestAt;
} FAKE_COMPONENTS;

static FAKE_COMPONENTS *g_components;

static APPLE_AGX_BACKEND_BOOL dummy_queue_create(void *Context) {
  return Context != NULL ? APPLE_AGX_BACKEND_TRUE : APPLE_AGX_BACKEND_FALSE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxG13QueueProviderInitialize(
    APPLE_AGX_G13_QUEUE_PROVIDER *Provider,
    const APPLE_AGX_G13_QUEUE_RUNTIME_CONFIG *Config,
    const APPLE_AGX_G13_QUEUE_RUNTIME_IO *RuntimeIo,
    const APPLE_AGX_G13_QUEUE_PROVIDER_IO *ProviderIo) {
  assert(Provider != NULL && Config != NULL && RuntimeIo != NULL &&
         ProviderIo != NULL);
  assert(Config->Ta.EventNumber == 0u);
  assert(Config->D3.EventNumber == 1u);
  assert(RuntimeIo->Context != NULL && RuntimeIo->SendRunMessage != NULL);
  memset(Provider, 0, sizeof(*Provider));
  Provider->Phase = AppleAgxG13QueueProviderInitialized;
  ++g_components->QueueInitializeCalls;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxG13QueueProviderInstall(
    APPLE_AGX_BACKEND_IO *Io) {
  assert(Io != NULL && Io->Context != NULL);
  ++g_components->QueueInstallCalls;
  Io->Queues.Create = dummy_queue_create;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformComposerInitialize(
    APPLE_AGX_PLATFORM_COMPOSER *Composer,
    const APPLE_AGX_PLATFORM_COMPOSER_CONFIG *Config,
    APPLE_AGX_BACKEND_IO *Io) {
  assert(Composer != NULL && Config != NULL && Io != NULL);
  assert(Config->QueueProvider != NULL && Config->Runtime != NULL);
  memset(Composer, 0, sizeof(*Composer));
  Composer->Initialized = APPLE_AGX_BACKEND_TRUE;
  memset(Io, 0, sizeof(*Io));
  Io->Context = Composer;
  ++g_components->ComposerInitializeCalls;
  return APPLE_AGX_BACKEND_TRUE;
}

APPLE_AGX_BACKEND_BOOL AppleAgxPlatformComposerIngestEvent(
    APPLE_AGX_PLATFORM_COMPOSER *Composer, const unsigned char *Message,
    APPLE_AGX_BACKEND_U32 MessageBytes,
    APPLE_AGX_BACKEND_U32 *CompletedFence) {
  assert(Composer != NULL && Composer->Initialized && Message != NULL &&
         MessageBytes == APPLE_AGX_G13_EVENT_MESSAGE_SIZE &&
         CompletedFence != NULL);
  ++g_components->IngestCalls;
  if (g_components->FailIngestAt == g_components->IngestCalls)
    return APPLE_AGX_BACKEND_FALSE;
  *CompletedFence = Message[0];
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL flush_device(void *Context,
                                            const void *Address,
                                            APPLE_AGX_BACKEND_U32 Bytes) {
  FAKE_TRANSPORT *fake = Context;
  assert(Address != NULL && Bytes != 0u);
  ++fake->FlushDeviceCalls;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL flush_cpu(void *Context, const void *Address,
                                        APPLE_AGX_BACKEND_U32 Bytes) {
  FAKE_TRANSPORT *fake = Context;
  assert(Address != NULL && Bytes != 0u);
  ++fake->FlushCpuCalls;
  return APPLE_AGX_BACKEND_TRUE;
}

static void barrier(void *Context) {
  ++((FAKE_TRANSPORT *)Context)->BarrierCalls;
}

static APPLE_AGX_BACKEND_BOOL publish_u32(
    void *Context, volatile APPLE_AGX_BACKEND_U32 *Address,
    APPLE_AGX_BACKEND_U32 Value) {
  ++((FAKE_TRANSPORT *)Context)->PublishCalls;
  *Address = Value;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_U32 read_u32(
    void *Context, const volatile APPLE_AGX_BACKEND_U32 *Address) {
  (void)Context;
  return *Address;
}

static APPLE_AGX_BACKEND_BOOL ring_doorbell(
    void *Context, APPLE_AGX_BACKEND_U32 Doorbell) {
  FAKE_TRANSPORT *fake = Context;
  ++fake->DoorbellCalls;
  fake->LastDoorbell = Doorbell;
  return APPLE_AGX_BACKEND_TRUE;
}

static APPLE_AGX_BACKEND_BOOL quiesce(void *Context,
                                      APPLE_AGX_BACKEND_U32 Fence) {
  (void)Context;
  return Fence != 0u ? APPLE_AGX_BACKEND_TRUE : APPLE_AGX_BACKEND_FALSE;
}

static APPLE_AGX_PLATFORM_TRANSPORT_IO transport_io(FAKE_TRANSPORT *Fake) {
  APPLE_AGX_PLATFORM_TRANSPORT_IO io;
  memset(&io, 0, sizeof(io));
  io.Context = Fake;
  io.FlushForDevice = flush_device;
  io.FlushForCpu = flush_cpu;
  io.MemoryBarrier = barrier;
  io.PublishU32 = publish_u32;
  io.ReadU32 = read_u32;
  io.RingDoorbell = ring_doorbell;
  io.Quiesce = quiesce;
  return io;
}

static APPLE_AGX_BACKEND_BOOL queue_flush(
    void *Context, const void *Address, APPLE_AGX_BACKEND_U32 Bytes) {
  return flush_device(Context, Address, Bytes);
}

static APPLE_AGX_BACKEND_BOOL queue_build(
    void *Context, const APPLE_AGX_BACKEND_JOB_IMAGE *Job,
    APPLE_AGX_BACKEND_U32 Fence,
    APPLE_AGX_G13_QUEUE_RUNTIME_SUBMISSION *Submission) {
  (void)Context;
  (void)Job;
  (void)Fence;
  (void)Submission;
  return APPLE_AGX_BACKEND_FALSE;
}

static void prepare_channel_memory(APPLE_AGX_CHANNEL_MEMORY_OWNER *Owner,
                                   unsigned char Storage[35][0x4000]) {
  unsigned int index;
  memset(Owner, 0, sizeof(*Owner));
  memset(Storage, 0, 35u * 0x4000u);
  Owner->Initialized = 1u;
  Owner->Built = 1u;
  Owner->ObjectCount = APPLE_AGX_CHANNEL_MEMORY_OBJECT_COUNT;
  for (index = 0u; index < APPLE_AGX_CHANNEL_MEMORY_OBJECT_COUNT; ++index) {
    Owner->Objects[index].CpuAddress = Storage[index];
    Owner->Objects[index].DeviceAddress = 0x100000000ULL + index * 0x10000ULL;
    Owner->Objects[index].Length = 0x4000u;
    Owner->Objects[index].State = AppleAgxMemoryGpuMapped;
  }
  Owner->Objects[AppleAgxChannelMemoryCommandRingBase + 3u].Length = 0x3000u;
  Owner->Objects[AppleAgxChannelMemoryCommandRingBase + 4u].Length = 0x3000u;
  Owner->Objects[AppleAgxChannelMemoryEventRing].Length = 0x3800u;
}

static void test_exact_group1_bindings(void) {
  APPLE_AGX_CHANNEL_MEMORY_OWNER owner;
  APPLE_AGX_PLATFORM_CHANNEL_BINDINGS bindings;
  unsigned char storage[35][0x4000];
  prepare_channel_memory(&owner, storage);
  memset(&bindings, 0, sizeof(bindings));

  assert(AppleAgxPlatformProviderBindChannels(&owner, &bindings));
  assert(bindings.Ta.StateCpuAddress == storage[3]);
  assert(bindings.Ta.RingCpuAddress == storage[15]);
  assert(bindings.Ta.Doorbell == 4u);
  assert(bindings.D3.StateCpuAddress == storage[4]);
  assert(bindings.D3.RingCpuAddress == storage[16]);
  assert(bindings.D3.Doorbell == 5u);
  assert(bindings.Event.StateCpuAddress == storage[26]);
  assert(bindings.Event.RingCpuAddress == storage[27]);

  owner.Built = 0u;
  assert(!AppleAgxPlatformProviderBindChannels(&owner, &bindings));
  owner.Built = 1u;
  owner.Objects[15].Length = 0x2fffu;
  assert(!AppleAgxPlatformProviderBindChannels(&owner, &bindings));
}

static void test_exact_run_channel_publication(void) {
  APPLE_AGX_CHANNEL_MEMORY_OWNER owner;
  APPLE_AGX_PLATFORM_CHANNEL_BINDINGS bindings;
  APPLE_AGX_PLATFORM_TRANSPORT_IO io;
  FAKE_TRANSPORT fake = {0};
  unsigned char storage[35][0x4000];
  unsigned char message[APPLE_AGX_G13_RUN_MESSAGE_SIZE];
  volatile APPLE_AGX_BACKEND_U32 *read;
  volatile APPLE_AGX_BACKEND_U32 *write;
  unsigned int index;

  prepare_channel_memory(&owner, storage);
  assert(AppleAgxPlatformProviderBindChannels(&owner, &bindings));
  io = transport_io(&fake);
  for (index = 0u; index < sizeof(message); ++index)
    message[index] = (unsigned char)(index + 1u);

  read = (volatile APPLE_AGX_BACKEND_U32 *)(storage[3] + 0x00u);
  write = (volatile APPLE_AGX_BACKEND_U32 *)(storage[3] + 0x20u);
  *read = 0u;
  *write = 0u;
  assert(AppleAgxPlatformProviderPublishRun(
      &bindings, &io, AppleAgxG13QueueTa, message));
  assert(*write == 1u);
  assert(memcmp(storage[15], message, sizeof(message)) == 0);
  assert(fake.LastDoorbell == 4u);

  read = (volatile APPLE_AGX_BACKEND_U32 *)(storage[4] + 0x00u);
  write = (volatile APPLE_AGX_BACKEND_U32 *)(storage[4] + 0x20u);
  *read = 2u;
  *write = 255u;
  assert(AppleAgxPlatformProviderPublishRun(
      &bindings, &io, AppleAgxG13Queue3d, message));
  assert(*write == 0u);
  assert(memcmp(storage[16] + 255u * sizeof(message), message,
                sizeof(message)) == 0);
  assert(fake.LastDoorbell == 5u);

  *read = 1u;
  *write = 0u;
  assert(!AppleAgxPlatformProviderPublishRun(
      &bindings, &io, AppleAgxG13Queue3d, message));
  assert(fake.DoorbellCalls == 2u);

  io.FlushForDevice = NULL;
  assert(!AppleAgxPlatformProviderPublishRun(
      &bindings, &io, AppleAgxG13QueueTa, message));
}

static APPLE_AGX_PLATFORM_PROVIDER_CONFIG provider_config(
    APPLE_AGX_CHANNEL_MEMORY_OWNER *Owner, FAKE_TRANSPORT *Transport,
    APPLE_AGX_BACKEND_RUNTIME *Runtime) {
  APPLE_AGX_PLATFORM_PROVIDER_CONFIG config;
  static APPLE_AGX_FIRMWARE_IO firmware;
  static APPLE_AGX_BACKEND_IO render;
  memset(&config, 0, sizeof(config));
  memset(&firmware, 0, sizeof(firmware));
  memset(&render, 0, sizeof(render));
  config.ChannelMemory = Owner;
  config.Transport = transport_io(Transport);
  config.Firmware = &firmware;
  config.Render = &render;
  config.Runtime = Runtime;
  config.QueueRuntimeIo.Context = Transport;
  config.QueueRuntimeIo.FlushForDevice = queue_flush;
  config.QueueRuntimeIo.MemoryBarrier = barrier;
  config.QueueRuntimeIo.PublishU32 = publish_u32;
  config.QueueRuntimeIo.ReadU32 = read_u32;
  config.QueueRuntimeIo.SendRunMessage = NULL;
  config.QueueRuntimeIo.Quiesce = quiesce;
  config.QueueProviderIo.Context = Transport;
  config.QueueProviderIo.BuildSubmission = queue_build;
  config.QueueConfig.Ta.QueueType = AppleAgxG13QueueTa;
  config.QueueConfig.D3.QueueType = AppleAgxG13Queue3d;
  config.QueueConfig.TimeoutTicks = 500u;
  return config;
}

static void test_persistent_owner_and_bounded_event_drain(void) {
  APPLE_AGX_CHANNEL_MEMORY_OWNER owner;
  APPLE_AGX_PLATFORM_PROVIDER provider;
  APPLE_AGX_PLATFORM_PROVIDER_CONFIG config;
  APPLE_AGX_BACKEND_RUNTIME runtime;
  APPLE_AGX_BACKEND_IO io;
  FAKE_TRANSPORT transport = {0};
  FAKE_COMPONENTS components = {0};
  unsigned char storage[35][0x4000];
  volatile APPLE_AGX_BACKEND_U32 *event_read;
  volatile APPLE_AGX_BACKEND_U32 *event_write;
  APPLE_AGX_BACKEND_U32 drained = 0u;
  APPLE_AGX_BACKEND_U32 completed = 0u;

  memset(&provider, 0, sizeof(provider));
  memset(&runtime, 0, sizeof(runtime));
  memset(&io, 0, sizeof(io));
  prepare_channel_memory(&owner, storage);
  config = provider_config(&owner, &transport, &runtime);
  g_components = &components;

  assert(AppleAgxPlatformProviderInitialize(&provider, &config, &io));
  assert(provider.Initialized);
  assert(provider.EventPair.Ta == 0u && provider.EventPair.D3 == 1u);
  assert(components.QueueInitializeCalls == 1u);
  assert(components.QueueInstallCalls == 1u);
  assert(components.ComposerInitializeCalls == 1u);

  event_read = (volatile APPLE_AGX_BACKEND_U32 *)(storage[26] + 0x00u);
  event_write = (volatile APPLE_AGX_BACKEND_U32 *)(storage[26] + 0x20u);
  *event_read = 0u;
  *event_write = 3u;
  storage[27][0x00u] = 7u;
  storage[27][0x38u] = 8u;
  storage[27][0x70u] = 9u;

  assert(AppleAgxPlatformProviderDrainEvents(
      &provider, 2u, &drained, &completed));
  assert(drained == 2u && completed == 8u && *event_read == 2u);
  assert(components.IngestCalls == 2u);

  components.FailIngestAt = 3u;
  assert(!AppleAgxPlatformProviderDrainEvents(
      &provider, 2u, &drained, &completed));
  assert(drained == 0u && *event_read == 2u);
  assert(components.IngestCalls == 3u);

  components.FailIngestAt = 0u;
  assert(AppleAgxPlatformProviderDrainEvents(
      &provider, 2u, &drained, &completed));
  assert(drained == 1u && completed == 9u && *event_read == 3u);
  assert(AppleAgxPlatformProviderDestroy(&provider));
  assert(!provider.Initialized);

  config.Transport.FlushForCpu = NULL;
  assert(!AppleAgxPlatformProviderInitialize(&provider, &config, &io));
}

int main(void) {
  test_exact_group1_bindings();
  test_exact_run_channel_publication();
  test_persistent_owner_and_bounded_event_drain();
  puts("apple_agx_platform_provider_test: ok");
  return 0;
}
