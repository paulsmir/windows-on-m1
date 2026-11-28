#ifndef RENDER_FW_RESTART_DRILL_H
#define RENDER_FW_RESTART_DRILL_H

/* H1 follow-up (EXP3038, architect 2026-11-28): the warm restart records the
 * state it starts from and, when a step fails, the RTKit session's own
 * result; and it refuses BEFORE its first destructive step when a
 * precondition does not hold, leaving the GPU untouched. Device value
 * Wom1FwRestartDrill (REG_BINARY, written by the drill escape). Pure data and
 * the precondition rule only, so the host tests build it as is. */

#define ADMISSION_FW_RESTART_DRILL_RECEIPT_VERSION 1u

/* Precondition bits (0 = every precondition holds). */
#define ADMISSION_FW_PRE_RTKIT_NOT_RUNNING 0x001u /* session says the CPU is stopped */
#define ADMISSION_FW_PRE_BOOT_NOT_READY    0x002u /* management boot not Ready: the orderly stop would force */
#define ADMISSION_FW_PRE_STOP_IN_PROGRESS  0x004u /* StopPhase not Idle: a half stop is pending */
#define ADMISSION_FW_PRE_CRASHED           0x008u /* crash latch set: an orderly stop cannot be answered */
#define ADMISSION_FW_PRE_CPU_CONTROL_UNREAD 0x010u /* CPU_CONTROL could not be read */
#define ADMISSION_FW_PRE_RUN_CLEAR         0x020u /* RUN already reads 0: nothing to stop, state unknown */
#define ADMISSION_FW_PRE_NO_ISR            0x040u /* the mailbox line is listed but the ISR does not own the runtime */

typedef struct _ADMISSION_FW_RESTART_ENTRY {
  unsigned int BootPhase;        /* APPLE_AGX_RTKIT_BOOT_PHASE */
  unsigned int StopPhase;        /* APPLE_AGX_RTKIT_STOP_PHASE */
  unsigned int Running, CpuReady, Crashed;
  unsigned int LineListed, IsrOwnsRuntime;
  unsigned int RingPending;      /* messages in the ISR ring (head - tail) */
  unsigned int CpuControl, CpuControlValid;
  unsigned int InboxControl, InboxValid;
  unsigned int OutboxControl, OutboxValid;
} ADMISSION_FW_RESTART_ENTRY;

typedef struct _ADMISSION_FW_RESTART_DRILL_RECEIPT {
  unsigned int Version, Bytes;
  unsigned int Operation;        /* ADMISSION_FW_RESTART_DRILL_* of the request */
  unsigned int Preconditions;    /* ADMISSION_FW_PRE_* found at entry (0 = all held) */
  unsigned int Refused;          /* 1: refused before the first destructive step */
  unsigned int Stage, Status;    /* where the attempt ended (none for reads / a refusal) */
  ADMISSION_FW_RESTART_ENTRY Entry;
  /* Failure detail of the ASC stop: the RTKit session result of
   * AppleAgxRtkitSessionStopForRestart (0xffffffff = not reached), the stop
   * phase reached, and the messages the stop wait skipped / echoed. */
  unsigned int SessionResult, StopPhaseReached;
  unsigned int StopSkipped, StopEchoed, StopFirstSkippedEndpoint;
  unsigned long long StopFirstSkippedPayload; /* at offset 104: no padding */
} ADMISSION_FW_RESTART_DRILL_RECEIPT;

/* The rule the restart applies before AppleAgxBackendRuntimeStopWarm: every
 * bit returned is a reason to refuse with the GPU untouched. BootReadyPhase
 * is AppleAgxRtkitBootReady, StopIdlePhase AppleAgxRtkitStopIdle, RunBit
 * APPLE_AGX_ASC_CPU_RUN (passed in so this header needs no other header). */
static __inline unsigned int AdmissionFwRestartPreconditions(
    const ADMISSION_FW_RESTART_ENTRY *e, unsigned int BootReadyPhase,
    unsigned int StopIdlePhase, unsigned int RunBit) {
  unsigned int r = 0u;
  if (e == 0) return 0xffffffffu;
  if (!e->Running) r |= ADMISSION_FW_PRE_RTKIT_NOT_RUNNING;
  if (e->BootPhase != BootReadyPhase) r |= ADMISSION_FW_PRE_BOOT_NOT_READY;
  if (e->StopPhase != StopIdlePhase) r |= ADMISSION_FW_PRE_STOP_IN_PROGRESS;
  if (e->Crashed) r |= ADMISSION_FW_PRE_CRASHED;
  if (!e->CpuControlValid) r |= ADMISSION_FW_PRE_CPU_CONTROL_UNREAD;
  else if ((e->CpuControl & RunBit) == 0u) r |= ADMISSION_FW_PRE_RUN_CLEAR;
  if (e->LineListed && !e->IsrOwnsRuntime) r |= ADMISSION_FW_PRE_NO_ISR;
  return r;
}

#endif
