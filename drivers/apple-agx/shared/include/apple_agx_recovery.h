#ifndef APPLE_AGX_RECOVERY_H
#define APPLE_AGX_RECOVERY_H

#include "apple_agx_state.h"

typedef enum _APPLE_AGX_RECOVERY_KIND {
  AppleAgxRecoveryEngine = 0,
  AppleAgxRecoveryAdapter,
} APPLE_AGX_RECOVERY_KIND;

typedef enum _APPLE_AGX_RECOVERY_PHASE {
  AppleAgxRecoveryIdle = 0,
  AppleAgxRecoveryAdmissionStopped,
  AppleAgxRecoveryQuiesced,
  AppleAgxRecoveryReady,
  AppleAgxRecoveryFailed,
} APPLE_AGX_RECOVERY_PHASE;

typedef enum _APPLE_AGX_RECOVERY_BACKEND_PHASE {
  AppleAgxRecoveryBackendStopped = 0,
  AppleAgxRecoveryBackendStarting,
  AppleAgxRecoveryBackendReady,
  AppleAgxRecoveryBackendSubmitted,
  AppleAgxRecoveryBackendFailed,
} APPLE_AGX_RECOVERY_BACKEND_PHASE;

typedef struct _APPLE_AGX_RECOVERY_SNAPSHOT {
  APPLE_AGX_U32 CompletedFence;
  APPLE_AGX_U32 LastSubmittedFence;
  APPLE_AGX_U32 HeadFence;
  APPLE_AGX_U32 QueueCount;
} APPLE_AGX_RECOVERY_SNAPSHOT;

typedef struct _APPLE_AGX_RECOVERY_TRANSACTION {
  APPLE_AGX_RECOVERY_KIND Kind;
  APPLE_AGX_RECOVERY_PHASE Phase;
  APPLE_AGX_RECOVERY_SNAPSHOT Before;
  APPLE_AGX_U32 OsLastCompletedFence;
  APPLE_AGX_U32 LastAbortedFence;
  APPLE_AGX_U32 NewCompletedFence;
  APPLE_AGX_U32 NewLastSubmittedFence;
} APPLE_AGX_RECOVERY_TRANSACTION;

void AppleAgxRecoveryInitialize(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery);
APPLE_AGX_BOOL AppleAgxRecoveryBegin(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_RECOVERY_KIND Kind,
    const APPLE_AGX_RECOVERY_SNAPSHOT *Before,
    APPLE_AGX_U32 OsLastCompletedFence);
APPLE_AGX_BOOL AppleAgxRecoveryRecordQuiesce(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_BOOL Quiesced);
APPLE_AGX_BOOL AppleAgxRecoveryRecordRestart(
    APPLE_AGX_RECOVERY_TRANSACTION *Recovery,
    APPLE_AGX_BOOL Ready);
APPLE_AGX_BOOL AppleAgxRecoveryCanReportEngineReset(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery);
APPLE_AGX_BOOL AppleAgxRecoveryCanReportAdapterReset(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery);
APPLE_AGX_BOOL AppleAgxRecoveryCanReportRestart(
    const APPLE_AGX_RECOVERY_TRANSACTION *Recovery);
APPLE_AGX_BOOL AppleAgxRecoveryEngineResponsive(
    APPLE_AGX_BOOL RuntimeStarted,
    APPLE_AGX_BOOL AdmissionStopped,
    APPLE_AGX_BOOL ResetRequested,
    APPLE_AGX_RECOVERY_BACKEND_PHASE BackendPhase);

#endif /* APPLE_AGX_RECOVERY_H */
