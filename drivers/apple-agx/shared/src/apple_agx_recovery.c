#include "apple_agx_recovery.h"

#define APPLE_AGX_RECOVERY_NULL ((void *)0)

static void AppleAgxRecoveryZero(void *Address, APPLE_AGX_U32 Bytes) {
  unsigned char *cursor = (unsigned char *)Address;
  APPLE_AGX_U32 index;
  for (index = 0u; index < Bytes; ++index)
    cursor[index] = 0u;
}

static APPLE_AGX_BOOL AppleAgxFenceRangeValid(APPLE_AGX_U32 First,
                                               APPLE_AGX_U32 Last) {
  return (APPLE_AGX_U32)(Last - First) < 0x80000000u
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

static APPLE_AGX_BOOL AppleAgxFenceInRange(APPLE_AGX_U32 Fence,
                                            APPLE_AGX_U32 First,
                                            APPLE_AGX_U32 Last) {
  APPLE_AGX_U32 span;
  APPLE_AGX_U32 offset;
  if (!AppleAgxFenceRangeValid(First, Last))
    return APPLE_AGX_FALSE;
  span = Last - First;
  offset = Fence - First;
  return offset <= span ? APPLE_AGX_TRUE : APPLE_AGX_FALSE;
}

void AppleAgxRecoveryInitialize(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery) {
  if (Recovery == APPLE_AGX_RECOVERY_NULL)
    return;
  AppleAgxRecoveryZero(Recovery, (APPLE_AGX_U32)sizeof(*Recovery));
  Recovery->Phase = AppleAgxRecoveryIdle;
}

APPLE_AGX_BOOL AppleAgxRecoveryBegin(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_RECOVERY_KIND Kind,
    const APPLE_AGX_RECOVERY_SNAPSHOT *Before,
    APPLE_AGX_U32 OsLastCompletedFence) {
  if (Recovery == APPLE_AGX_RECOVERY_NULL ||
      Before == APPLE_AGX_RECOVERY_NULL ||
      Recovery->Phase != AppleAgxRecoveryIdle ||
      (Kind != AppleAgxRecoveryEngine &&
       Kind != AppleAgxRecoveryAdapter) ||
      !AppleAgxFenceInRange(OsLastCompletedFence,
                            Before->CompletedFence,
                            Before->LastSubmittedFence) ||
      (Before->QueueCount == 0u &&
       (Before->HeadFence != 0u ||
        Before->LastSubmittedFence != Before->CompletedFence)) ||
      (Before->QueueCount != 0u &&
       (Before->HeadFence == 0u ||
        !AppleAgxFenceInRange(Before->HeadFence,
                              OsLastCompletedFence,
                              Before->LastSubmittedFence))))
    return APPLE_AGX_FALSE;

  Recovery->Kind = Kind;
  Recovery->Before = *Before;
  Recovery->OsLastCompletedFence = OsLastCompletedFence;
  Recovery->LastAbortedFence = Before->QueueCount == 0u
                                   ? OsLastCompletedFence
                                   : Before->HeadFence;
  if (Kind == AppleAgxRecoveryAdapter) {
    Recovery->NewCompletedFence = Before->LastSubmittedFence;
    Recovery->NewLastSubmittedFence = Before->LastSubmittedFence;
  } else {
    /*
     * The backend has one hardware submission in flight: the FIFO head.
     * Fences after it exist only in the software queue and must remain
     * eligible for dxgkrnl resubmission after the engine reset.
     */
    Recovery->NewCompletedFence = Recovery->LastAbortedFence;
    Recovery->NewLastSubmittedFence = Recovery->LastAbortedFence;
  }
  Recovery->Phase = AppleAgxRecoveryAdmissionStopped;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRecoveryRecordQuiesce(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_BOOL Quiesced) {
  if (Recovery == APPLE_AGX_RECOVERY_NULL ||
      Recovery->Phase != AppleAgxRecoveryAdmissionStopped)
    return APPLE_AGX_FALSE;
  if (!Quiesced) {
    Recovery->Phase = AppleAgxRecoveryFailed;
    return APPLE_AGX_FALSE;
  }
  Recovery->Phase = AppleAgxRecoveryQuiesced;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRecoveryRecordRestart(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_BOOL Ready) {
  if (Recovery == APPLE_AGX_RECOVERY_NULL ||
      Recovery->Phase != AppleAgxRecoveryQuiesced)
    return APPLE_AGX_FALSE;
  if (!Ready) {
    Recovery->Phase = AppleAgxRecoveryFailed;
    return APPLE_AGX_FALSE;
  }
  Recovery->Phase = AppleAgxRecoveryReady;
  return APPLE_AGX_TRUE;
}

APPLE_AGX_BOOL AppleAgxRecoveryCanReportEngineReset(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery) {
  return Recovery != APPLE_AGX_RECOVERY_NULL &&
                 Recovery->Kind == AppleAgxRecoveryEngine &&
                 Recovery->Phase == AppleAgxRecoveryReady
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxRecoveryCanReportAdapterReset(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery) {
  return Recovery != APPLE_AGX_RECOVERY_NULL &&
                 Recovery->Kind == AppleAgxRecoveryAdapter &&
                 (Recovery->Phase == AppleAgxRecoveryQuiesced ||
                  Recovery->Phase == AppleAgxRecoveryReady)
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxRecoveryCanReportRestart(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery) {
  return Recovery != APPLE_AGX_RECOVERY_NULL &&
                 Recovery->Kind == AppleAgxRecoveryAdapter &&
                 Recovery->Phase == AppleAgxRecoveryReady
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}

APPLE_AGX_BOOL AppleAgxRecoveryEngineResponsive(
    APPLE_AGX_BOOL RuntimeStarted,
    APPLE_AGX_BOOL AdmissionStopped,
    APPLE_AGX_BOOL ResetRequested,
    APPLE_AGX_RECOVERY_BACKEND_PHASE BackendPhase) {
  return RuntimeStarted && !AdmissionStopped && !ResetRequested &&
                 BackendPhase == AppleAgxRecoveryBackendReady
             ? APPLE_AGX_TRUE
             : APPLE_AGX_FALSE;
}
