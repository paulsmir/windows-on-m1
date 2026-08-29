#include "apple_agx_gfx_handoff.h"

#define APPLE_AGX_GFX_HANDOFF_NULL ((void *)0)

static unsigned char AppleAgxGfxHandoffIoValid(
    const APPLE_AGX_GFX_HANDOFF_IO *io) {
  return (unsigned char)(io != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Read8 != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Read32 != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Write8 != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Write32 != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Barrier != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Relax != APPLE_AGX_GFX_HANDOFF_NULL &&
                         io->Now != APPLE_AGX_GFX_HANDOFF_NULL);
}

static unsigned char AppleAgxGfxHandoffRead8(
    APPLE_AGX_GFX_HANDOFF_STATE *state, unsigned int offset,
    unsigned char *value) {
  if (state->Io.Read8(state->Io.Context, offset, value) == 0u)
    return 0u;
  state->Io.Barrier(state->Io.Context);
  return 1u;
}

static unsigned char AppleAgxGfxHandoffRead32(
    APPLE_AGX_GFX_HANDOFF_STATE *state, unsigned int offset,
    unsigned int *value) {
  if (state->Io.Read32(state->Io.Context, offset, value) == 0u)
    return 0u;
  state->Io.Barrier(state->Io.Context);
  return 1u;
}

static unsigned char AppleAgxGfxHandoffWrite8(
    APPLE_AGX_GFX_HANDOFF_STATE *state, unsigned int offset,
    unsigned char value) {
  if (state->Io.Write8(state->Io.Context, offset, value) == 0u)
    return 0u;
  state->Io.Barrier(state->Io.Context);
  return 1u;
}

static unsigned char AppleAgxGfxHandoffWrite32(
    APPLE_AGX_GFX_HANDOFF_STATE *state, unsigned int offset,
    unsigned int value) {
  if (state->Io.Write32(state->Io.Context, offset, value) == 0u)
    return 0u;
  state->Io.Barrier(state->Io.Context);
  return 1u;
}

static unsigned char AppleAgxGfxHandoffTimedOut(
    APPLE_AGX_GFX_HANDOFF_STATE *state, unsigned long long start,
    unsigned long long timeout_ticks) {
  return (unsigned char)((state->Io.Now(state->Io.Context) - start) >=
                         timeout_ticks);
}

static APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffRelinquish(
    APPLE_AGX_GFX_HANDOFF_STATE *state,
    APPLE_AGX_GFX_HANDOFF_RESULT result) {
  if (AppleAgxGfxHandoffWrite8(state,
                              APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET,
                              0u) == 0u)
    return AppleAgxGfxHandoffResultAccessFailed;
  return result;
}

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffBindJ313(
    APPLE_AGX_GFX_HANDOFF_STATE *State,
    const APPLE_AGX_GFX_HANDOFF_REGION *Region,
    const APPLE_AGX_GFX_HANDOFF_IO *Io) {
  if (State == APPLE_AGX_GFX_HANDOFF_NULL ||
      Region == APPLE_AGX_GFX_HANDOFF_NULL ||
      AppleAgxGfxHandoffIoValid(Io) == 0u || State->Bound != 0u)
    return AppleAgxGfxHandoffResultInvalidArgument;
  if (Region->PhysicalBase != J313_AGX_G2_HANDOFF_BASE ||
      Region->Length != (unsigned int)J313_AGX_G2_HANDOFF_SIZE ||
      Region->Length < APPLE_AGX_GFX_HANDOFF_MINIMUM_SIZE)
    return AppleAgxGfxHandoffResultInvalidGeometry;

  State->Region = *Region;
  State->Io = *Io;
  State->Locked = 0u;
  State->Bound = 1u;
  return AppleAgxGfxHandoffResultOk;
}

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffAcquire(
    APPLE_AGX_GFX_HANDOFF_STATE *State,
    unsigned long long TimeoutTicks) {
  unsigned long long start;
  unsigned char firmware_locked;
  unsigned int turn;

  if (State == APPLE_AGX_GFX_HANDOFF_NULL || State->Bound == 0u ||
      State->Locked != 0u)
    return AppleAgxGfxHandoffResultInvalidState;

  start = State->Io.Now(State->Io.Context);
  if (AppleAgxGfxHandoffWrite8(State,
                              APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET,
                              1u) == 0u)
    return AppleAgxGfxHandoffResultAccessFailed;

  for (;;) {
    if (AppleAgxGfxHandoffRead8(State,
                               APPLE_AGX_GFX_HANDOFF_LOCK_FW_OFFSET,
                               &firmware_locked) == 0u)
      return AppleAgxGfxHandoffRelinquish(
          State, AppleAgxGfxHandoffResultAccessFailed);
    if (firmware_locked == 0u) {
      State->Locked = 1u;
      return AppleAgxGfxHandoffResultOk;
    }

    if (AppleAgxGfxHandoffRead32(State,
                                APPLE_AGX_GFX_HANDOFF_TURN_OFFSET,
                                &turn) == 0u)
      return AppleAgxGfxHandoffRelinquish(
          State, AppleAgxGfxHandoffResultAccessFailed);
    if (turn != 0u) {
      if (AppleAgxGfxHandoffWrite8(
              State, APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET, 0u) == 0u)
        return AppleAgxGfxHandoffResultAccessFailed;
      for (;;) {
        if (AppleAgxGfxHandoffRead32(
                State, APPLE_AGX_GFX_HANDOFF_TURN_OFFSET, &turn) == 0u)
          return AppleAgxGfxHandoffResultAccessFailed;
        if (turn == 0u)
          break;
        if (AppleAgxGfxHandoffTimedOut(State, start, TimeoutTicks) != 0u)
          return AppleAgxGfxHandoffResultTimeout;
        State->Io.Relax(State->Io.Context);
      }
      if (AppleAgxGfxHandoffWrite8(
              State, APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET, 1u) == 0u)
        return AppleAgxGfxHandoffResultAccessFailed;
      continue;
    }

    if (AppleAgxGfxHandoffTimedOut(State, start, TimeoutTicks) != 0u)
      return AppleAgxGfxHandoffRelinquish(
          State, AppleAgxGfxHandoffResultTimeout);
    State->Io.Relax(State->Io.Context);
  }
}

APPLE_AGX_GFX_HANDOFF_RESULT AppleAgxGfxHandoffRelease(
    APPLE_AGX_GFX_HANDOFF_STATE *State) {
  if (State == APPLE_AGX_GFX_HANDOFF_NULL || State->Bound == 0u ||
      State->Locked == 0u)
    return AppleAgxGfxHandoffResultInvalidState;
  if (AppleAgxGfxHandoffWrite32(State,
                               APPLE_AGX_GFX_HANDOFF_TURN_OFFSET,
                               1u) == 0u)
    return AppleAgxGfxHandoffResultAccessFailed;
  if (AppleAgxGfxHandoffWrite8(State,
                              APPLE_AGX_GFX_HANDOFF_LOCK_AP_OFFSET,
                              0u) == 0u)
    return AppleAgxGfxHandoffResultAccessFailed;
  State->Locked = 0u;
  return AppleAgxGfxHandoffResultOk;
}
