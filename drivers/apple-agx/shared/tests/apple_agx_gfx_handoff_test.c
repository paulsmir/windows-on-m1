#include "apple_agx_gfx_handoff.h"

#include <assert.h>
#include <string.h>

#define MAX_EVENTS 64u

typedef struct _FAKE_HANDOFF {
  unsigned char Memory[J313_AGX_G2_HANDOFF_SIZE];
  unsigned long long Now;
  unsigned long long AdvancePerRelax;
  unsigned int RelaxCount;
  unsigned int BarrierCount;
  unsigned int EventCount;
  unsigned int Events[MAX_EVENTS];
  unsigned char ReleaseFirmwareOnRelax;
  unsigned char FailAccess;
} FAKE_HANDOFF;

enum {
  EventReadLockFw = 1,
  EventReadTurn,
  EventWriteLockApSet,
  EventWriteLockApClear,
  EventWriteTurnFw,
  EventBarrier,
  EventRelax,
};

static void record_event(FAKE_HANDOFF *fake, unsigned int event) {
  assert(fake->EventCount < MAX_EVENTS);
  fake->Events[fake->EventCount++] = event;
}

static unsigned char read8(void *context, unsigned int offset,
                           unsigned char *value) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  if (fake->FailAccess != 0u || value == 0 || offset >= sizeof(fake->Memory))
    return 0u;
  if (offset == APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET)
    record_event(fake, EventReadLockFw);
  *value = fake->Memory[offset];
  return 1u;
}

static unsigned char read32(void *context, unsigned int offset,
                            unsigned int *value) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  unsigned int index;
  if (fake->FailAccess != 0u || value == 0 ||
      offset > sizeof(fake->Memory) - 4u)
    return 0u;
  if (offset == APPLE_AGX_GFX_HANDOFF_TURN_OFFSET)
    record_event(fake, EventReadTurn);
  *value = 0u;
  for (index = 0u; index < 4u; ++index)
    *value |= (unsigned int)fake->Memory[offset + index] << (index * 8u);
  return 1u;
}

static unsigned char write8(void *context, unsigned int offset,
                            unsigned char value) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  if (fake->FailAccess != 0u || offset >= sizeof(fake->Memory))
    return 0u;
  if (offset == APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET)
    record_event(fake,
                 value != 0u ? EventWriteLockApSet : EventWriteLockApClear);
  fake->Memory[offset] = value;
  return 1u;
}

static unsigned char write32(void *context, unsigned int offset,
                             unsigned int value) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  unsigned int index;
  if (fake->FailAccess != 0u || offset > sizeof(fake->Memory) - 4u)
    return 0u;
  if (offset == APPLE_AGX_GFX_HANDOFF_TURN_OFFSET && value == 1u)
    record_event(fake, EventWriteTurnFw);
  for (index = 0u; index < 4u; ++index)
    fake->Memory[offset + index] = (unsigned char)(value >> (index * 8u));
  return 1u;
}

static void barrier(void *context) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  ++fake->BarrierCount;
  record_event(fake, EventBarrier);
}

static void relax_cpu(void *context) {
  FAKE_HANDOFF *fake = (FAKE_HANDOFF *)context;
  ++fake->RelaxCount;
  fake->Now += fake->AdvancePerRelax;
  record_event(fake, EventRelax);
  if (fake->ReleaseFirmwareOnRelax != 0u) {
    fake->Memory[APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET] = 0u;
    fake->Memory[APPLE_AGX_GFX_HANDOFF_TURN_OFFSET] = 0u;
  }
}

static unsigned long long now(void *context) {
  return ((FAKE_HANDOFF *)context)->Now;
}

static APPLE_AGX_GFX_HANDOFF_IO handoff_io(FAKE_HANDOFF *fake) {
  APPLE_AGX_GFX_HANDOFF_IO io;
  io.Context = fake;
  io.Read8 = read8;
  io.Read32 = read32;
  io.Write8 = write8;
  io.Write32 = write32;
  io.Barrier = barrier;
  io.Relax = relax_cpu;
  io.Now = now;
  return io;
}

static APPLE_AGX_GFX_HANDOFF_REGION j313_region(void) {
  APPLE_AGX_GFX_HANDOFF_REGION region;
  region.PhysicalBase = J313_AGX_G2_HANDOFF_BASE;
  region.Length = (unsigned int)J313_AGX_G2_HANDOFF_SIZE;
  return region;
}

static APPLE_AGX_GFX_HANDOFF_STATE handoff_state(FAKE_HANDOFF *fake) {
  APPLE_AGX_GFX_HANDOFF_STATE state;
  APPLE_AGX_GFX_HANDOFF_IO io = handoff_io(fake);
  APPLE_AGX_GFX_HANDOFF_REGION region = j313_region();
  memset(&state, 0, sizeof(state));
  assert(AppleAgxGfxHandoffBindJ313(&state, &region, &io) ==
         AppleAgxGfxHandoffResultOk);
  return state;
}

static void test_rejects_wrong_geometry_and_incomplete_io(void) {
  FAKE_HANDOFF fake;
  APPLE_AGX_GFX_HANDOFF_STATE state;
  APPLE_AGX_GFX_HANDOFF_IO io;
  APPLE_AGX_GFX_HANDOFF_REGION region;

  memset(&fake, 0, sizeof(fake));
  memset(&state, 0, sizeof(state));
  io = handoff_io(&fake);
  region = j313_region();
  region.PhysicalBase += 0x4000ULL;
  assert(AppleAgxGfxHandoffBindJ313(&state, &region, &io) ==
         AppleAgxGfxHandoffResultInvalidGeometry);
  region = j313_region();
  region.Length -= 1u;
  assert(AppleAgxGfxHandoffBindJ313(&state, &region, &io) ==
         AppleAgxGfxHandoffResultInvalidGeometry);
  region = j313_region();
  io.Barrier = 0;
  assert(AppleAgxGfxHandoffBindJ313(&state, &region, &io) ==
         AppleAgxGfxHandoffResultInvalidArgument);
}

static void test_uncontended_acquire_and_release_use_barriers(void) {
  FAKE_HANDOFF fake;
  APPLE_AGX_GFX_HANDOFF_STATE state;

  memset(&fake, 0, sizeof(fake));
  state = handoff_state(&fake);
  assert(AppleAgxGfxHandoffAcquire(&state, 10ULL) ==
         AppleAgxGfxHandoffResultOk);
  assert(state.Locked == 1u);
  assert(fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 1u);
  assert(fake.EventCount == 4u);
  assert(fake.Events[0] == EventWriteLockApSet);
  assert(fake.Events[1] == EventBarrier);
  assert(fake.Events[2] == EventReadLockFw);
  assert(fake.Events[3] == EventBarrier);

  assert(AppleAgxGfxHandoffRelease(&state) ==
         AppleAgxGfxHandoffResultOk);
  assert(state.Locked == 0u);
  assert(fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 0u);
  assert(fake.Memory[APPLE_AGX_GFX_HANDOFF_TURN_OFFSET] == 1u);
  assert(fake.Events[4] == EventWriteTurnFw);
  assert(fake.Events[5] == EventBarrier);
  assert(fake.Events[6] == EventWriteLockApClear);
  assert(fake.Events[7] == EventBarrier);
}

static void test_contention_yields_turn_then_reacquires(void) {
  FAKE_HANDOFF fake;
  APPLE_AGX_GFX_HANDOFF_STATE state;

  memset(&fake, 0, sizeof(fake));
  fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET] = 1u;
  fake.Memory[APPLE_AGX_GFX_HANDOFF_TURN_OFFSET] = 1u;
  fake.AdvancePerRelax = 1ULL;
  fake.ReleaseFirmwareOnRelax = 1u;
  state = handoff_state(&fake);

  assert(AppleAgxGfxHandoffAcquire(&state, 10ULL) ==
         AppleAgxGfxHandoffResultOk);
  assert(state.Locked == 1u);
  assert(fake.RelaxCount == 1u);
  assert(fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 1u);
  assert(fake.BarrierCount == 8u);
}

static void test_timeout_relinquishes_ap_lock(void) {
  FAKE_HANDOFF fake;
  APPLE_AGX_GFX_HANDOFF_STATE state;

  memset(&fake, 0, sizeof(fake));
  fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET] = 1u;
  fake.AdvancePerRelax = 2ULL;
  state = handoff_state(&fake);

  assert(AppleAgxGfxHandoffAcquire(&state, 5ULL) ==
         AppleAgxGfxHandoffResultTimeout);
  assert(state.Locked == 0u);
  assert(fake.Memory[APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET] == 0u);
  assert(fake.RelaxCount == 3u);
}

static void test_state_and_access_fail_closed(void) {
  FAKE_HANDOFF fake;
  APPLE_AGX_GFX_HANDOFF_STATE state;

  memset(&fake, 0, sizeof(fake));
  state = handoff_state(&fake);
  assert(AppleAgxGfxHandoffRelease(&state) ==
         AppleAgxGfxHandoffResultInvalidState);
  fake.FailAccess = 1u;
  assert(AppleAgxGfxHandoffAcquire(&state, 10ULL) ==
         AppleAgxGfxHandoffResultAccessFailed);
  assert(state.Locked == 0u);
}

int main(void) {
  test_rejects_wrong_geometry_and_incomplete_io();
  test_uncontended_acquire_and_release_use_barriers();
  test_contention_yields_turn_then_reacquires();
  test_timeout_relinquishes_ap_lock();
  test_state_and_access_fail_closed();
  return 0;
}
