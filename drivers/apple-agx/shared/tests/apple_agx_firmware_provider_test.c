#include "apple_agx_firmware_provider.h"

#include <assert.h>
#include <string.h>

typedef struct _FAKE_PLATFORM {
  unsigned char Passive;
  unsigned char Powered;
  unsigned char UatCreated;
  unsigned char AscRunning;
  unsigned char FirmwareEndpoint;
  unsigned char DoorbellEndpoint;
  unsigned char RootsPublished;
  unsigned char FailNextReleaseWrite;
  unsigned int PublishCount;
  unsigned int UnpublishCount;
  unsigned long long NowMs;
  unsigned char Handoff[J313_AGX_G2_HANDOFF_SIZE];
} FAKE_PLATFORM;

static unsigned char passive(void *context) {
  return ((FAKE_PLATFORM *)context)->Passive;
}

static unsigned long long now_ms(void *context) {
  return ((FAKE_PLATFORM *)context)->NowMs;
}

static unsigned char power_on(void *context, unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (fake->Powered)
    return 0u;
  fake->Powered = 1u;
  return 1u;
}

static unsigned char power_off(void *context, unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->Powered)
    return 0u;
  fake->Powered = 0u;
  return 1u;
}

static unsigned char create_uat(void *context, unsigned long long deadline,
                                APPLE_AGX_UAT_TTBR_PAIR *pair,
                                unsigned long long *initdata_address) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->Powered || fake->UatCreated)
    return 0u;
  fake->UatCreated = 1u;
  pair->Ttbr0 = 0x1003ULL;
  pair->Ttbr1 = 0x2003ULL;
  *initdata_address = 0x1500000000ULL;
  return 1u;
}

static unsigned char destroy_uat(void *context, unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->UatCreated || fake->RootsPublished)
    return 0u;
  fake->UatCreated = 0u;
  return 1u;
}

static unsigned char boot_asc(void *context, unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->UatCreated || fake->AscRunning)
    return 0u;
  fake->AscRunning = 1u;
  return 1u;
}

static unsigned char stop_asc(void *context, unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->AscRunning)
    return 0u;
  fake->AscRunning = 0u;
  fake->FirmwareEndpoint = 0u;
  fake->DoorbellEndpoint = 0u;
  return 1u;
}

static unsigned char start_endpoint(void *context, unsigned int endpoint,
                                    unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  if (!fake->AscRunning)
    return 0u;
  if (endpoint == J313_AGX_G2_FIRMWARE_ENDPOINT) {
    if (fake->FirmwareEndpoint)
      return 0u;
    fake->FirmwareEndpoint = 1u;
    return 1u;
  }
  if (endpoint == J313_AGX_G2_DOORBELL_ENDPOINT) {
    if (fake->DoorbellEndpoint)
      return 0u;
    fake->DoorbellEndpoint = 1u;
    return 1u;
  }
  return 0u;
}

static unsigned char publish_roots(void *context,
                                   const APPLE_AGX_UAT_TTBR_PAIR *pair) {
  FAKE_PLATFORM *fake = context;
  assert(fake->Handoff[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 1u);
  assert(pair->Ttbr0 == 0x1003ULL && pair->Ttbr1 == 0x2003ULL);
  if (fake->RootsPublished)
    return 0u;
  fake->RootsPublished = 1u;
  ++fake->PublishCount;
  return 1u;
}

static unsigned char unpublish_roots(void *context) {
  FAKE_PLATFORM *fake = context;
  assert(fake->Handoff[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 1u);
  if (!fake->RootsPublished)
    return 0u;
  fake->RootsPublished = 0u;
  ++fake->UnpublishCount;
  return 1u;
}

static unsigned char send_initdata(void *context,
                                   unsigned long long address,
                                   unsigned long long deadline) {
  FAKE_PLATFORM *fake = context;
  assert(fake->NowMs <= deadline);
  return (unsigned char)(fake->AscRunning && fake->RootsPublished &&
                         address == 0x1500000000ULL);
}

static unsigned char read8(void *context, unsigned int offset,
                           unsigned char *value) {
  FAKE_PLATFORM *fake = context;
  if (offset >= sizeof(fake->Handoff))
    return 0u;
  *value = fake->Handoff[offset];
  return 1u;
}

static unsigned char read32(void *context, unsigned int offset,
                            unsigned int *value) {
  FAKE_PLATFORM *fake = context;
  unsigned int index;
  if (offset > sizeof(fake->Handoff) - 4u)
    return 0u;
  *value = 0u;
  for (index = 0u; index < 4u; ++index)
    *value |= (unsigned int)fake->Handoff[offset + index] << (index * 8u);
  return 1u;
}

static unsigned char write8(void *context, unsigned int offset,
                            unsigned char value) {
  FAKE_PLATFORM *fake = context;
  if (offset >= sizeof(fake->Handoff))
    return 0u;
  if (offset == APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET && value == 0u &&
      fake->FailNextReleaseWrite) {
    fake->FailNextReleaseWrite = 0u;
    return 0u;
  }
  fake->Handoff[offset] = value;
  return 1u;
}

static unsigned char write32(void *context, unsigned int offset,
                             unsigned int value) {
  FAKE_PLATFORM *fake = context;
  unsigned int index;
  if (offset > sizeof(fake->Handoff) - 4u)
    return 0u;
  for (index = 0u; index < 4u; ++index)
    fake->Handoff[offset + index] =
        (unsigned char)(value >> (index * 8u));
  return 1u;
}

static void barrier(void *context) { (void)context; }
static void relax(void *context) { ++((FAKE_PLATFORM *)context)->NowMs; }

static APPLE_AGX_GFX_HANDOFF_STATE bind_handoff(FAKE_PLATFORM *fake) {
  APPLE_AGX_GFX_HANDOFF_STATE state;
  APPLE_AGX_GFX_HANDOFF_REGION region = {
      J313_AGX_G2_HANDOFF_BASE, (unsigned int)J313_AGX_G2_HANDOFF_SIZE};
  APPLE_AGX_GFX_HANDOFF_IO io = {fake,  read8, read32, write8,
                                 write32, barrier, relax,  now_ms};
  memset(&state, 0, sizeof(state));
  assert(AppleAgxGfxHandoffBindJ313(&state, &region, &io) ==
         AppleAgxGfxHandoffResultOk);
  return state;
}

static APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES primitives(
    FAKE_PLATFORM *fake) {
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES result = {
      fake,          passive,       now_ms,       power_on,
      power_off,     create_uat,    destroy_uat,  boot_asc,
      stop_asc,      start_endpoint, publish_roots, unpublish_roots,
      send_initdata,
  };
  return result;
}

static void start_through_endpoints(APPLE_AGX_FIRMWARE_IO *io) {
  assert(io->PowerOn(io->Context, 100u));
  assert(io->CreateFirmwareUat(io->Context, 100u));
  assert(io->BootAsc(io->Context, 100u));
  assert(io->StartEndpoint(io->Context, J313_AGX_G2_FIRMWARE_ENDPOINT,
                           100u));
  assert(io->StartEndpoint(io->Context, J313_AGX_G2_DOORBELL_ENDPOINT,
                           100u));
}

static void test_missing_semantics_are_explicit_and_fail_closed(void) {
  FAKE_PLATFORM fake = {.Passive = 1u};
  APPLE_AGX_GFX_HANDOFF_STATE handoff = bind_handoff(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES ops = primitives(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER provider;
  APPLE_AGX_FIRMWARE_IO io;
  unsigned int blockers = APPLE_AGX_FIRMWARE_PROVIDER_BLOCKER_STOP_ENDPOINT |
                          APPLE_AGX_FIRMWARE_PROVIDER_BLOCKER_DEVICE_CONTROL |
                          APPLE_AGX_FIRMWARE_PROVIDER_BLOCKER_IDLE_TIMESTAMP |
                          APPLE_AGX_FIRMWARE_PROVIDER_BLOCKER_HEARTBEAT;

  memset(&provider, 0, sizeof(provider));
  memset(&io, 0, sizeof(io));
  assert(AppleAgxFirmwareProviderInitialize(&provider, &ops, &handoff, &io) ==
         AppleAgxFirmwareProviderResultOk);
  assert(AppleAgxFirmwareProviderBlockers(&provider) == blockers);
  assert(!AppleAgxFirmwareProviderIsReady(&provider));
  assert(!io.StopEndpoint(io.Context, J313_AGX_G2_FIRMWARE_ENDPOINT, 100u));
  assert(!io.SendDeviceControlInit(io.Context, 100u));
  assert(!io.UpdateIdleTimestamp(io.Context, 100u));
  assert(!io.ObserveHeartbeat(io.Context, 100u));
}

static void test_publication_holds_exact_handoff_lock(void) {
  FAKE_PLATFORM fake = {.Passive = 1u};
  APPLE_AGX_GFX_HANDOFF_STATE handoff = bind_handoff(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES ops = primitives(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER provider;
  APPLE_AGX_FIRMWARE_IO io;
  unsigned long long address = 0u;

  memset(&provider, 0, sizeof(provider));
  assert(AppleAgxFirmwareProviderInitialize(&provider, &ops, &handoff, &io) ==
         AppleAgxFirmwareProviderResultOk);
  start_through_endpoints(&io);
  assert(io.PublishInitdata(io.Context, 100u, &address));
  assert(address == 0x1500000000ULL);
  assert(fake.PublishCount == 1u && fake.RootsPublished);
  assert(!handoff.Locked);
  assert(io.SendInitdata(io.Context, address, 100u));
  assert(io.UnpublishInitdata(io.Context, 100u));
  assert(fake.UnpublishCount == 1u && !fake.RootsPublished);
  assert(!handoff.Locked);
}

static void test_release_failure_compensates_publication(void) {
  FAKE_PLATFORM fake = {.Passive = 1u};
  APPLE_AGX_GFX_HANDOFF_STATE handoff = bind_handoff(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES ops = primitives(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER provider;
  APPLE_AGX_FIRMWARE_IO io;
  unsigned long long address = 0u;

  memset(&provider, 0, sizeof(provider));
  assert(AppleAgxFirmwareProviderInitialize(&provider, &ops, &handoff, &io) ==
         AppleAgxFirmwareProviderResultOk);
  start_through_endpoints(&io);
  fake.FailNextReleaseWrite = 1u;
  assert(!io.PublishInitdata(io.Context, 100u, &address));
  assert(address == 0u);
  assert(fake.PublishCount == 1u);
  assert(fake.UnpublishCount == 1u);
  assert(!fake.RootsPublished);
  assert(!handoff.Locked);
}

static void test_coordinator_rolls_back_every_available_primitive(void) {
  FAKE_PLATFORM fake = {.Passive = 1u};
  APPLE_AGX_GFX_HANDOFF_STATE handoff = bind_handoff(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES ops = primitives(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER provider;
  APPLE_AGX_FIRMWARE firmware;
  APPLE_AGX_FIRMWARE_IO io;

  memset(&provider, 0, sizeof(provider));
  assert(AppleAgxFirmwareProviderInitialize(&provider, &ops, &handoff, &io) ==
         AppleAgxFirmwareProviderResultOk);
  AppleAgxFirmwareInitialize(&firmware);
  assert(AppleAgxFirmwareStart(&firmware, &io) ==
         AppleAgxFirmwareResultCleanupFailed);
  assert(firmware.Phase == AppleAgxFirmwareFailed);
  assert(firmware.CompletedMask ==
         (APPLE_AGX_FIRMWARE_ENDPOINT |
          APPLE_AGX_FIRMWARE_DOORBELL_ENDPOINT));
  assert(!fake.Powered);
  assert(!fake.UatCreated);
  assert(!fake.AscRunning);
  assert(!fake.RootsPublished);
  assert(fake.PublishCount == 1u && fake.UnpublishCount == 1u);
}

static void test_passive_lifetime_is_enforced(void) {
  FAKE_PLATFORM fake = {.Passive = 1u};
  APPLE_AGX_GFX_HANDOFF_STATE handoff = bind_handoff(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER_PRIMITIVES ops = primitives(&fake);
  APPLE_AGX_FIRMWARE_PROVIDER provider;
  APPLE_AGX_FIRMWARE_IO io;

  memset(&provider, 0, sizeof(provider));
  assert(AppleAgxFirmwareProviderInitialize(&provider, &ops, &handoff, &io) ==
         AppleAgxFirmwareProviderResultOk);
  fake.Passive = 0u;
  assert(!io.PowerOn(io.Context, 100u));
  assert(!fake.Powered);
  assert(AppleAgxFirmwareProviderDestroy(&provider) ==
         AppleAgxFirmwareProviderResultInvalidState);
  fake.Passive = 1u;
  assert(AppleAgxFirmwareProviderDestroy(&provider) ==
         AppleAgxFirmwareProviderResultOk);
}

int main(void) {
  test_missing_semantics_are_explicit_and_fail_closed();
  test_publication_holds_exact_handoff_lock();
  test_release_failure_compensates_publication();
  test_coordinator_rolls_back_every_available_primitive();
  test_passive_lifetime_is_enforced();
  return 0;
}
