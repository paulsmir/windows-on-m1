#include "apple_agx_rtkit_session.h"
#include "apple_agx_rtkit_endpoints.h"

#define APPLE_AGX_RTKIT_SESSION_NULL ((void *)0)

static APPLE_AGX_RTKIT_SESSION_RESULT
AppleAgxRtkitSessionAscResult(APPLE_AGX_ASC_RESULT Result) {
  switch (Result) {
  case AppleAgxAscResultOk:
    return AppleAgxRtkitSessionResultOk;
  case AppleAgxAscResultInvalidArgument:
    return AppleAgxRtkitSessionResultInvalidArgument;
  case AppleAgxAscResultTimeout:
    return AppleAgxRtkitSessionResultTimeout;
  case AppleAgxAscResultClockRegression:
    return AppleAgxRtkitSessionResultClockRegression;
  default:
    return AppleAgxRtkitSessionResultTransportFailed;
  }
}

static APPLE_AGX_RTKIT_BOOL AppleAgxRtkitSessionMessageIsEventWake(
    const APPLE_AGX_ASC_MESSAGE *Message) {
  return Message != APPLE_AGX_RTKIT_SESSION_NULL &&
                 Message->Endpoint == 0x20u &&
                 ((Message->Payload >> 48u) & 0xffffu) == 0x42u
             ? APPLE_AGX_RTKIT_TRUE
             : APPLE_AGX_RTKIT_FALSE;
}

static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionSendOutput(
    const APPLE_AGX_ASC_IO *Io, const APPLE_AGX_RTKIT_BOOT_OUTPUT *Output,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_U32 index;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  for (index = 0u; index < Output->Count; ++index) {
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscSend(Io, Output->Message[index], 0u, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
  }
  return AppleAgxRtkitSessionResultOk;
}

static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionForceRunOff(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_RTKIT_SESSION_RESULT OriginalResult) {
  APPLE_AGX_ASC_RESULT stop_result =
      AppleAgxAscSetRun(Io, APPLE_AGX_ASC_FALSE);
  if (stop_result == AppleAgxAscResultOk) {
    Session->Running = APPLE_AGX_RTKIT_FALSE;
    Session->StopPhase = AppleAgxRtkitStopComplete;
  }
  return stop_result == AppleAgxAscResultOk
             ? OriginalResult
             : AppleAgxRtkitSessionResultCleanupFailed;
}

static void AppleAgxRtkitSessionRuntimeReset(APPLE_AGX_RTKIT_SESSION *Session) {
  unsigned int i;
  Session->RuntimeSystemSeen = Session->RuntimeEchoed = 0u;
  Session->RuntimeSkippedBuffer = Session->RuntimeSkippedOther = 0u;
  Session->RuntimeEchoPending = Session->RuntimeEchoDropped = 0u;
  Session->RuntimeLastSystemEndpoint = 0u;
  Session->RuntimeLastSystemPayload = 0u;
  for (i = 0u; i < 16u; ++i) Session->RuntimeSeenByEndpoint[i] = 0u;
  for (i = 0u; i < 8u; ++i) {
    Session->RuntimePendingPayload[i] = 0u;
    Session->RuntimePendingEndpoint[i] = 0u;
  }
}

/* Runtime echo, non-blocking: a full inbox defers it (8 slots, oldest first
 * on the next drain); a full deferral ring drops and counts it. */
static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionRuntimeEcho(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_RTKIT_U64 Payload, APPLE_AGX_RTKIT_U32 Endpoint) {
  APPLE_AGX_ASC_BOOL sent = APPLE_AGX_ASC_FALSE;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if (Session->RuntimeEchoPending == 0u) {
    result = AppleAgxRtkitSessionAscResult(AppleAgxAscTrySend(Io, Payload, Endpoint, &sent));
    if (result != AppleAgxRtkitSessionResultOk) return result;
    if (sent) { ++Session->RuntimeEchoed; return AppleAgxRtkitSessionResultOk; }
  }
  if (Session->RuntimeEchoPending >= 8u) { ++Session->RuntimeEchoDropped; return AppleAgxRtkitSessionResultOk; }
  Session->RuntimePendingPayload[Session->RuntimeEchoPending] = Payload;
  Session->RuntimePendingEndpoint[Session->RuntimeEchoPending] = Endpoint;
  ++Session->RuntimeEchoPending;
  return AppleAgxRtkitSessionResultOk;
}

static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionRuntimeFlush(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io) {
  while (Session->RuntimeEchoPending != 0u) {
    APPLE_AGX_ASC_BOOL sent = APPLE_AGX_ASC_FALSE;
    unsigned int i;
    APPLE_AGX_RTKIT_SESSION_RESULT result = AppleAgxRtkitSessionAscResult(AppleAgxAscTrySend(
        Io, Session->RuntimePendingPayload[0], Session->RuntimePendingEndpoint[0], &sent));
    if (result != AppleAgxRtkitSessionResultOk) return result;
    if (!sent) return AppleAgxRtkitSessionResultOk;
    ++Session->RuntimeEchoed;
    --Session->RuntimeEchoPending;
    for (i = 0u; i < Session->RuntimeEchoPending; ++i) {
      Session->RuntimePendingPayload[i] = Session->RuntimePendingPayload[i + 1u];
      Session->RuntimePendingEndpoint[i] = Session->RuntimePendingEndpoint[i + 1u];
    }
  }
  return AppleAgxRtkitSessionResultOk;
}

void AppleAgxRtkitSessionInitialize(APPLE_AGX_RTKIT_SESSION *Session) {
  if (Session == APPLE_AGX_RTKIT_SESSION_NULL)
    return;
  AppleAgxRtkitBootInitialize(&Session->Boot);
  Session->Running = APPLE_AGX_RTKIT_FALSE;
  Session->CpuReady = APPLE_AGX_RTKIT_FALSE;
  Session->InboxBeforeInitValid = APPLE_AGX_RTKIT_FALSE;
  Session->InboxAfterInitValid = APPLE_AGX_RTKIT_FALSE;
  Session->InboxAtFailureValid = APPLE_AGX_RTKIT_FALSE;
  Session->OutboxAtFailureValid = APPLE_AGX_RTKIT_FALSE;
  Session->InboxControlBeforeInit = 0u;
  Session->InboxControlAfterInit = 0u;
  Session->InboxControlAtFailure = 0u;
  Session->OutboxControlAtFailure = 0u;
  Session->ReceivedCount = 0u;
  Session->LastRxEndpoint = 0u;
  Session->LastRxPayload = 0u;
  Session->CrashlogGpuAddress = 0u;
  Session->CrashlogCapacityBytes = 0u;
  Session->CrashlogRequestedBytes = 0u;
  Session->CrashlogReplySent = APPLE_AGX_RTKIT_FALSE;
  Session->CrashlogCrashed = APPLE_AGX_RTKIT_FALSE;
  Session->StopSkipped = 0u;
  Session->StopFirstSkippedEndpoint = 0u;
  Session->StopFirstSkippedPayload = 0u;
  Session->StopEchoed = 0u;
  Session->BootSystemSeen = 0u;
  AppleAgxRtkitSessionRuntimeReset(Session);
  Session->StopPhase = AppleAgxRtkitStopIdle;
}

static void AppleAgxRtkitSessionCaptureFailureMailbox(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io) {
  if (AppleAgxAscReadInboxControl(Io, &Session->InboxControlAtFailure) ==
      AppleAgxAscResultOk)
    Session->InboxAtFailureValid = APPLE_AGX_RTKIT_TRUE;
  if (AppleAgxAscReadOutboxControl(Io, &Session->OutboxControlAtFailure) ==
      AppleAgxAscResultOk)
    Session->OutboxAtFailureValid = APPLE_AGX_RTKIT_TRUE;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionStartCpuAndInitializeHandoff(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_GFX_HANDOFF_STATE *Handoff,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  APPLE_AGX_ASC_U32 cpu_status = 0u;

  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (Session->Running != APPLE_AGX_RTKIT_FALSE)
    return AppleAgxRtkitSessionResultInvalidState;
  if (Session->StopPhase != AppleAgxRtkitStopIdle &&
      Session->StopPhase != AppleAgxRtkitStopComplete)
    return AppleAgxRtkitSessionResultInvalidState;
  Session->StopPhase = AppleAgxRtkitStopIdle;
  Session->CpuReady = APPLE_AGX_RTKIT_FALSE;
  Session->ReceivedCount = 0u;
  Session->LastRxEndpoint = 0u;
  Session->LastRxPayload = 0u;
  Session->CrashlogRequestedBytes = 0u;
  Session->CrashlogReplySent = APPLE_AGX_RTKIT_FALSE;
  Session->CrashlogCrashed = APPLE_AGX_RTKIT_FALSE;
  Session->StopSkipped = 0u;
  Session->StopFirstSkippedEndpoint = 0u;
  Session->StopFirstSkippedPayload = 0u;
  Session->StopEchoed = 0u;
  Session->BootSystemSeen = 0u;
  AppleAgxRtkitSessionRuntimeReset(Session);
  AppleAgxRtkitBootInitialize(&Session->Boot);

  result = AppleAgxRtkitSessionAscResult(
      AppleAgxAscSetRun(Io, APPLE_AGX_ASC_TRUE));
  if (result != AppleAgxRtkitSessionResultOk)
    return result;
  Session->Running = APPLE_AGX_RTKIT_TRUE;
  result = AppleAgxRtkitSessionAscResult(
      AppleAgxAscWaitRunning(Io, DeadlineMs, &cpu_status));
  if (result != AppleAgxRtkitSessionResultOk)
    return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
  Session->CpuReady = APPLE_AGX_RTKIT_TRUE;
  /* Asahi initializes the firmware handoff after CPU_READY and before the
   * management HELLO exchange; firmware otherwise waits for this transition. */
  if (Handoff != APPLE_AGX_RTKIT_SESSION_NULL &&
      AppleAgxGfxHandoffInitialize(Handoff, DeadlineMs) !=
          AppleAgxGfxHandoffResultOk)
    return AppleAgxRtkitSessionForceRunOff(
        Session, Io, AppleAgxRtkitSessionResultTimeout);
  return AppleAgxRtkitSessionResultOk;
}

static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionCrashlog(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_RTKIT_U64 Payload, APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_U64 reply;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if ((Payload >> 52) != 1u)
    return AppleAgxRtkitSessionResultProtocolViolation;
  if (Session->CrashlogReplySent) {
    Session->CrashlogCrashed = APPLE_AGX_RTKIT_TRUE;
    return AppleAgxRtkitSessionResultFirmwareCrashed;
  }
  Session->CrashlogRequestedBytes =
      (APPLE_AGX_RTKIT_U32)((Payload >> 44) & 0xffu) << 12;
  /* Never adopt a firmware-supplied address or invent backing for a grant. */
  if ((Payload & ((1ULL << 44) - 1u)) != 0u ||
      Session->CrashlogRequestedBytes == 0u ||
      Session->CrashlogRequestedBytes > Session->CrashlogCapacityBytes ||
      Session->CrashlogGpuAddress <
          (1ULL << 44) - (1ULL << J313_AGX_G2_UAT_INPUT_ADDRESS_BITS) ||
      Session->CrashlogGpuAddress >= (1ULL << 44) ||
      (Session->CrashlogGpuAddress & 0x3fffu) != 0u ||
      Session->CrashlogCapacityBytes == 0u ||
      Session->CrashlogCapacityBytes > 0xff000u ||
      (Session->CrashlogCapacityBytes & 0x3fffu) != 0u ||
      Session->CrashlogCapacityBytes >
          (1ULL << 44) - Session->CrashlogGpuAddress)
    return AppleAgxRtkitSessionResultProtocolViolation;
  reply = (1ULL << 52) |
          ((APPLE_AGX_RTKIT_U64)(Session->CrashlogCapacityBytes >> 12) << 44) |
          Session->CrashlogGpuAddress;
  result = AppleAgxRtkitSessionAscResult(AppleAgxAscSend(Io, reply, 1u, DeadlineMs));
  if (result == AppleAgxRtkitSessionResultOk)
    Session->CrashlogReplySent = APPLE_AGX_RTKIT_TRUE;
  return result;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionCompleteManagementBootstrap(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_ASC_MESSAGE message;
  APPLE_AGX_RTKIT_BOOT_OUTPUT output;
  APPLE_AGX_RTKIT_BOOT_RESULT boot_result;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (!Session->Running || !Session->CpuReady ||
      Session->StopPhase != AppleAgxRtkitStopIdle ||
      AppleAgxRtkitBootIsReady(&Session->Boot))
    return AppleAgxRtkitSessionResultInvalidState;
  AppleAgxRtkitBootInitialize(&Session->Boot);
  boot_result = AppleAgxRtkitBootBegin(&Session->Boot, &output);
  if (boot_result != AppleAgxRtkitBootResultOk)
    return AppleAgxRtkitSessionForceRunOff(
        Session, Io, AppleAgxRtkitSessionResultInvalidState);
  if (AppleAgxAscReadInboxControl(Io, &Session->InboxControlBeforeInit) ==
      AppleAgxAscResultOk)
    Session->InboxBeforeInitValid = APPLE_AGX_RTKIT_TRUE;
  result = AppleAgxRtkitSessionSendOutput(Io, &output, DeadlineMs);
  if (result != AppleAgxRtkitSessionResultOk)
    return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
  if (AppleAgxAscReadInboxControl(Io, &Session->InboxControlAfterInit) ==
      AppleAgxAscResultOk)
    Session->InboxAfterInitValid = APPLE_AGX_RTKIT_TRUE;

  while (AppleAgxRtkitBootIsReady(&Session->Boot) ==
         APPLE_AGX_RTKIT_FALSE) {
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscReceive(Io, &message, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk) {
      AppleAgxRtkitSessionCaptureFailureMailbox(Session, Io);
      return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
    }
    ++Session->ReceivedCount;
    Session->LastRxEndpoint = message.Endpoint;
    Session->LastRxPayload = message.Payload;
    if (message.Endpoint == 1u) {
      result = AppleAgxRtkitSessionCrashlog(Session, Io, message.Payload,
                                            DeadlineMs);
      if (result != AppleAgxRtkitSessionResultOk) {
        Session->Boot.Phase = AppleAgxRtkitBootFailed;
        return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
      }
      continue;
    }
    /* Architect ruling 2026-11-28: after the endpoint map, a message on a
     * system endpoint the boot started takes the runtime classifier (both
     * references dispatch syslog/ioreport/oslog inside the boot loop): echo
     * syslog LOG and ioreport 0x8/0xc, count and skip the rest (buffer
     * requests included). Never a violation for routine system traffic. */
    if (message.Endpoint != APPLE_AGX_RTKIT_EP_MANAGEMENT &&
        Session->Boot.EndpointMapComplete && message.Endpoint < 16u &&
        (Session->Boot.EndpointMap[0] & APPLE_AGX_RTKIT_SYSTEM_ENDPOINTS_STARTED &
         (1u << message.Endpoint)) != 0u) {
      APPLE_AGX_RTKIT_SYSTEM_ACTION action =
          AppleAgxRtkitSystemClassify(message.Endpoint, message.Payload);
      ++Session->BootSystemSeen;
      ++Session->RuntimeSystemSeen;
      ++Session->RuntimeSeenByEndpoint[message.Endpoint & 0xfu];
      Session->RuntimeLastSystemEndpoint = message.Endpoint;
      Session->RuntimeLastSystemPayload = message.Payload;
      if (action == AppleAgxRtkitSystemEcho) {
        /* the boot path is already bounded by DeadlineMs: a blocking send */
        result = AppleAgxRtkitSessionAscResult(
            AppleAgxAscSend(Io, message.Payload, message.Endpoint, DeadlineMs));
        if (result != AppleAgxRtkitSessionResultOk)
          return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
        ++Session->RuntimeEchoed;
      } else if (action == AppleAgxRtkitSystemSkipBuffer) {
        ++Session->RuntimeSkippedBuffer;
      } else {
        ++Session->RuntimeSkippedOther;
      }
      continue;
    }
    boot_result = AppleAgxRtkitBootHandle(
        &Session->Boot, message.Payload, message.Endpoint, &output);
    if (boot_result != AppleAgxRtkitBootResultOk)
      return AppleAgxRtkitSessionForceRunOff(
          Session, Io, AppleAgxRtkitSessionResultProtocolViolation);
    result = AppleAgxRtkitSessionSendOutput(Io, &output, DeadlineMs);
    if (result != AppleAgxRtkitSessionResultOk)
      return AppleAgxRtkitSessionForceRunOff(Session, Io, result);
  }
  return AppleAgxRtkitSessionResultOk;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionBoot(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_GFX_HANDOFF_STATE *Handoff,
    APPLE_AGX_RTKIT_PRE_MANAGEMENT Prepare, void *PrepareContext,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_SESSION_RESULT result =
      AppleAgxRtkitSessionStartCpuAndInitializeHandoff(Session, Io, Handoff,
                                                       DeadlineMs);
  if (result != AppleAgxRtkitSessionResultOk)
    return result;
  if (Prepare != APPLE_AGX_RTKIT_SESSION_NULL &&
      !Prepare(PrepareContext, DeadlineMs))
    return AppleAgxRtkitSessionForceRunOff(
        Session, Io, AppleAgxRtkitSessionResultTransportFailed);
  return AppleAgxRtkitSessionCompleteManagementBootstrap(Session, Io, DeadlineMs);
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionDrainRuntime(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_RTKIT_U32 MaxMessages, APPLE_AGX_RTKIT_U32 *Drained) {
  APPLE_AGX_ASC_MESSAGE message;
  APPLE_AGX_RTKIT_MANAGEMENT decoded;
  APPLE_AGX_ASC_BOOL available;
  APPLE_AGX_RTKIT_U32 count;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  if (Drained != APPLE_AGX_RTKIT_SESSION_NULL) *Drained = 0u;
  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL ||
      Drained == APPLE_AGX_RTKIT_SESSION_NULL || MaxMessages == 0u ||
      MaxMessages > APPLE_AGX_RTKIT_RUNTIME_DRAIN_LIMIT)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (Session->CrashlogCrashed)
    return AppleAgxRtkitSessionResultFirmwareCrashed;
  if (!Session->Running || !Session->CpuReady ||
      !AppleAgxRtkitBootIsReady(&Session->Boot) ||
      Session->StopPhase != AppleAgxRtkitStopIdle)
    return AppleAgxRtkitSessionResultInvalidState;
  result = AppleAgxRtkitSessionRuntimeFlush(Session, Io);
  if (result != AppleAgxRtkitSessionResultOk) return result;
  for (count = 0u; count < MaxMessages; ++count) {
    APPLE_AGX_RTKIT_SYSTEM_ACTION action;
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscTryReceive(Io, &message, &available));
    if (result != AppleAgxRtkitSessionResultOk) {
      AppleAgxRtkitSessionCaptureFailureMailbox(Session, Io);
      return result;
    }
    if (!available) return AppleAgxRtkitSessionResultOk;
    ++*Drained;
    ++Session->ReceivedCount;
    Session->LastRxEndpoint = message.Endpoint;
    Session->LastRxPayload = message.Payload;
    if (AppleAgxRtkitSessionMessageIsEventWake(&message)) continue;
    if (message.Endpoint == 0u &&
        AppleAgxRtkitDecodeManagement(message.Payload, &decoded) &&
        decoded.Type == AppleAgxRtkitManagementPong) continue;
    /* The crash buffer was provisioned during bootstrap.  Do not allocate or
     * enter a blocking reply handshake from runtime notification polling. */
    if (message.Endpoint == APPLE_AGX_RTKIT_EP_CRASHLOG &&
        APPLE_AGX_RTKIT_SYSTEM_TYPE(message.Payload) == APPLE_AGX_RTKIT_TYPE_CRASHLOG_CRASH &&
        Session->CrashlogReplySent) {
      Session->CrashlogCrashed = APPLE_AGX_RTKIT_TRUE;
      AppleAgxRtkitSessionCaptureFailureMailbox(Session, Io);
      return AppleAgxRtkitSessionResultFirmwareCrashed;
    }
    action = AppleAgxRtkitSystemClassify(message.Endpoint, message.Payload);
    if (action != AppleAgxRtkitSystemNotSystem) {
      /* Robustness row (2026-11-28): system endpoints the boot started are
       * answered as Linux / m1n1 do (apple_agx_rtkit_endpoints.h), not
       * treated as a protocol violation that fails the scheduler. */
      ++Session->RuntimeSystemSeen;
      ++Session->RuntimeSeenByEndpoint[message.Endpoint & 0xfu];
      Session->RuntimeLastSystemEndpoint = message.Endpoint;
      Session->RuntimeLastSystemPayload = message.Payload;
      if (action == AppleAgxRtkitSystemEcho) {
        result = AppleAgxRtkitSessionRuntimeEcho(Session, Io, message.Payload, message.Endpoint);
        if (result != AppleAgxRtkitSessionResultOk) return result;
      } else if (action == AppleAgxRtkitSystemSkipBuffer) {
        ++Session->RuntimeSkippedBuffer;
      } else {
        ++Session->RuntimeSkippedOther; /* incl. crashlog messages other than a crash after the reply */
      }
      continue;
    }
    AppleAgxRtkitSessionCaptureFailureMailbox(Session, Io);
    return AppleAgxRtkitSessionResultProtocolViolation;
  }
  return AppleAgxRtkitSessionResultOk;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionHeartbeat(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_ASC_MESSAGE message;
  APPLE_AGX_RTKIT_MANAGEMENT decoded;
  APPLE_AGX_RTKIT_SESSION_RESULT result;

  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (!Session->Running || !Session->CpuReady ||
      !AppleAgxRtkitBootIsReady(&Session->Boot) ||
      Session->StopPhase != AppleAgxRtkitStopIdle)
    return AppleAgxRtkitSessionResultInvalidState;

  result = AppleAgxRtkitSessionAscResult(
      AppleAgxAscSend(Io, AppleAgxRtkitPing(), 0u, DeadlineMs));
  if (result != AppleAgxRtkitSessionResultOk)
    return result;
  for (;;) {
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscReceive(Io, &message, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk) {
      AppleAgxRtkitSessionCaptureFailureMailbox(Session, Io);
      return result;
    }
    ++Session->ReceivedCount;
    Session->LastRxEndpoint = message.Endpoint;
    Session->LastRxPayload = message.Payload;
    if (message.Endpoint == 0u &&
        AppleAgxRtkitDecodeManagement(message.Payload, &decoded) &&
        decoded.Type == AppleAgxRtkitManagementPong)
      return AppleAgxRtkitSessionResultOk;
    if (!AppleAgxRtkitSessionMessageIsEventWake(&message))
      return AppleAgxRtkitSessionResultProtocolViolation;
  }
}

/* Orderly stop: wait for the management power ack of exactly this state.
 * As Asahi Linux (rtkit.c: the power-state waiters sleep on a completion
 * while the RX work keeps dispatching every endpoint) and m1n1 (rtkit.c
 * rtkit_switch_power_state: an unexpected message is logged, the wait goes
 * on) do, messages that are not that ack are skipped and counted: other
 * endpoints (firmware events, syslog, the replies to the endpoint stops just
 * sent), other management types and an ack of another state. EXP3038: the
 * old form took the NEXT message and failed on anything else. A crashlog
 * message is the firmware dying: FirmwareCrashed, no further wait. The
 * deadline still bounds the whole wait (every receive checks it). */
static void AppleAgxRtkitSessionNoteSkipped(APPLE_AGX_RTKIT_SESSION *Session,
                                            const APPLE_AGX_ASC_MESSAGE *Message) {
  if (Session->StopSkipped == 0u) {
    Session->StopFirstSkippedEndpoint = Message->Endpoint;
    Session->StopFirstSkippedPayload = Message->Payload;
  }
  if (Session->StopSkipped != 0xffffffffu)
    ++Session->StopSkipped;
}

/* System messages the firmware waits to have answered, with the reply both
 * references send: the same message echoed on its own endpoint.
 *   syslog (ep 2) LOG, type 5 (bits 59:52): Linux rtkit.c
 *     apple_rtkit_syslog_rx_log ends in apple_rtkit_send_message(rtk,
 *     APPLE_RTKIT_EP_SYSLOG, msg, ...); m1n1 rtkit.c:630-634.
 *   ioreport (ep 4) types 0x8 and 0xc: Linux rtkit.c ioreport rx, "must be
 *     ACKed or the co-processor will hang"; m1n1 rtkit.c:630-634, 702-705.
 * Buffer requests (type 1) need an allocation the stop path cannot make and
 * are skipped and counted; syslog INIT (8) gets no reply in either. */
static APPLE_AGX_RTKIT_BOOL AppleAgxRtkitSessionNeedsEcho(
    const APPLE_AGX_ASC_MESSAGE *Message) {
  return (APPLE_AGX_RTKIT_BOOL)(AppleAgxRtkitSystemClassify(Message->Endpoint, Message->Payload) ==
                                AppleAgxRtkitSystemEcho);
}

static APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionWaitPower(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_RTKIT_MANAGEMENT_TYPE Type, APPLE_AGX_RTKIT_U32 State,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_ASC_MESSAGE message;
  APPLE_AGX_RTKIT_MANAGEMENT decoded;
  APPLE_AGX_RTKIT_SESSION_RESULT result;
  for (;;) {
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscReceive(Io, &message, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
    if (message.Endpoint == 0u &&
        AppleAgxRtkitDecodeManagement(message.Payload, &decoded) !=
            APPLE_AGX_RTKIT_FALSE &&
        decoded.Type == Type && decoded.State == State)
      return AppleAgxRtkitSessionResultOk;
    if (message.Endpoint == 1u) {
      Session->CrashlogCrashed = APPLE_AGX_RTKIT_TRUE;
      return AppleAgxRtkitSessionResultFirmwareCrashed;
    }
    if (AppleAgxRtkitSessionNeedsEcho(&message)) {
      /* Answered as Linux / m1n1 do; a failed reply is the transport's. */
      result = AppleAgxRtkitSessionAscResult(
          AppleAgxAscSend(Io, message.Payload, message.Endpoint, DeadlineMs));
      if (result != AppleAgxRtkitSessionResultOk)
        return result;
      if (Session->StopEchoed != 0xffffffffu)
        ++Session->StopEchoed;
      continue;
    }
    AppleAgxRtkitSessionNoteSkipped(Session, &message);
  }
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionStop(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_SESSION_RESULT result;

  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (Session->Running == APPLE_AGX_RTKIT_FALSE)
    return AppleAgxRtkitSessionResultOk;
  if (!AppleAgxRtkitBootIsReady(&Session->Boot))
    return AppleAgxRtkitSessionForceRunOff(
        Session, Io, AppleAgxRtkitSessionResultOk);
  if (Session->StopPhase > AppleAgxRtkitStopIopAcknowledged)
    return AppleAgxRtkitSessionResultInvalidState;

  if (Session->StopPhase == AppleAgxRtkitStopIdle) {
    /* A new stop: the skipped-message record covers this stop only (a
     * resumed stop after a timeout keeps it). */
    Session->StopSkipped = 0u;
    Session->StopFirstSkippedEndpoint = 0u;
    Session->StopFirstSkippedPayload = 0u;
    Session->StopEchoed = 0u;
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscSend(Io, AppleAgxRtkitSetApPower(0x10u), 0u, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
    Session->StopPhase = AppleAgxRtkitStopApRequested;
  }
  if (Session->StopPhase == AppleAgxRtkitStopApRequested) {
    result = AppleAgxRtkitSessionWaitPower(
        Session, Io, AppleAgxRtkitManagementSetApPower, 0x10u, DeadlineMs);
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
    Session->StopPhase = AppleAgxRtkitStopApAcknowledged;
  }
  if (Session->StopPhase == AppleAgxRtkitStopApAcknowledged) {
    result = AppleAgxRtkitSessionAscResult(
        AppleAgxAscSend(Io, AppleAgxRtkitSetIopPower(0x10u), 0u, DeadlineMs));
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
    Session->StopPhase = AppleAgxRtkitStopIopRequested;
  }
  if (Session->StopPhase == AppleAgxRtkitStopIopRequested) {
    result = AppleAgxRtkitSessionWaitPower(
        Session, Io, AppleAgxRtkitManagementIopPowerAck, 0x10u, DeadlineMs);
    if (result != AppleAgxRtkitSessionResultOk)
      return result;
    Session->StopPhase = AppleAgxRtkitStopIopAcknowledged;
  }

  result = AppleAgxRtkitSessionAscResult(
      AppleAgxAscSetRun(Io, APPLE_AGX_ASC_FALSE));
  if (result != AppleAgxRtkitSessionResultOk)
    return AppleAgxRtkitSessionResultCleanupFailed;
  Session->Running = APPLE_AGX_RTKIT_FALSE;
  AppleAgxRtkitBootInitialize(&Session->Boot);
  Session->StopPhase = AppleAgxRtkitStopComplete;
  return AppleAgxRtkitSessionResultOk;
}

/* TRUE only when CPU_CONTROL was read and its RUN bit is clear. */
static APPLE_AGX_RTKIT_BOOL AppleAgxRtkitSessionRunReadsOff(
    const APPLE_AGX_ASC_IO *Io) {
  APPLE_AGX_ASC_U32 control = APPLE_AGX_ASC_CPU_RUN;
  return AppleAgxAscReadCpuControl(Io, &control) == AppleAgxAscResultOk &&
                 (control & APPLE_AGX_ASC_CPU_RUN) == 0u
             ? APPLE_AGX_RTKIT_TRUE
             : APPLE_AGX_RTKIT_FALSE;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionStopForRestart(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io,
    APPLE_AGX_ASC_U64 DeadlineMs) {
  APPLE_AGX_RTKIT_SESSION_RESULT result;

  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  /* AppleAgxRtkitSessionStop clears RUN without a handshake when the
   * management boot is not Ready.  That is a forced stop; refuse it here. */
  if (Session->Running != APPLE_AGX_RTKIT_FALSE &&
      !AppleAgxRtkitBootIsReady(&Session->Boot))
    return AppleAgxRtkitSessionResultInvalidState;
  result = AppleAgxRtkitSessionStop(Session, Io, DeadlineMs);
  if (result != AppleAgxRtkitSessionResultOk)
    return result;
  if (!AppleAgxRtkitSessionRunReadsOff(Io)) {
    /* The write was accepted but RUN is not proven clear: the CPU counts as
     * running, so no start is accepted until a stop is proven. */
    Session->Running = APPLE_AGX_RTKIT_TRUE;
    return AppleAgxRtkitSessionResultCleanupFailed;
  }
  return AppleAgxRtkitSessionResultOk;
}

APPLE_AGX_RTKIT_SESSION_RESULT AppleAgxRtkitSessionForceStop(
    APPLE_AGX_RTKIT_SESSION *Session, const APPLE_AGX_ASC_IO *Io) {
  if (Session == APPLE_AGX_RTKIT_SESSION_NULL ||
      Io == APPLE_AGX_RTKIT_SESSION_NULL)
    return AppleAgxRtkitSessionResultInvalidArgument;
  if (AppleAgxAscSetRun(Io, APPLE_AGX_ASC_FALSE) != AppleAgxAscResultOk ||
      !AppleAgxRtkitSessionRunReadsOff(Io)) {
    /* Not proven stopped.  Whatever the session believed, a start must not
     * be accepted on top of a CPU that may still run. */
    Session->Running = APPLE_AGX_RTKIT_TRUE;
    return AppleAgxRtkitSessionResultCleanupFailed;
  }
  Session->Running = APPLE_AGX_RTKIT_FALSE;
  Session->CpuReady = APPLE_AGX_RTKIT_FALSE;
  AppleAgxRtkitBootInitialize(&Session->Boot);
  Session->StopPhase = AppleAgxRtkitStopComplete;
  return AppleAgxRtkitSessionResultOk;
}
