#include "apple_agx_rtkit_session.h"

#include <assert.h>
#include <string.h>

typedef struct _FAKE_SESSION_ASC {
  unsigned long long Now;
  unsigned int Control;
  unsigned long long ReceivePayload[16];
  unsigned int ReceiveEndpoint[16];
  unsigned int ReceiveCount;
  unsigned int ReceiveIndex;
  unsigned long long SendPayload[16];
  unsigned int SendEndpoint[16];
  unsigned int SendCount;
  unsigned long long PendingPayload;
  unsigned char FailWrite;
  unsigned char FailControlWrite;
  /* The write is accepted but the RUN bit does not clear. */
  unsigned char StickyRun;
  unsigned int CpuStatus[8];
  unsigned int CpuStatusCount;
  unsigned int CpuStatusIndex;
  unsigned int InboxControl[8];
  unsigned int InboxControlCount;
  unsigned int InboxControlIndex;
} FAKE_SESSION_ASC;

static unsigned long long FakeNow(void *Context) {
  return ((FAKE_SESSION_ASC *)Context)->Now++;
}

static unsigned char FakeRead32(void *Context, unsigned int Offset,
                                unsigned int *Value) {
  FAKE_SESSION_ASC *fake = Context;
  if (Offset == J313_AGX_G2_ASC_CPU_CONTROL_OFFSET)
    *Value = fake->Control;
  else if (Offset == J313_AGX_G2_ASC_CPU_STATUS_OFFSET) {
    if (fake->CpuStatusIndex < fake->CpuStatusCount)
      *Value = fake->CpuStatus[fake->CpuStatusIndex++];
    else
      *Value = APPLE_AGX_ASC_CPU_RUNNING;
  }
  else if (Offset == J313_AGX_G2_ASC_INBOX_CTRL_OFFSET) {
    if (fake->InboxControlIndex < fake->InboxControlCount)
      *Value = fake->InboxControl[fake->InboxControlIndex++];
    else
      *Value = 0u;
  }
  else if (Offset == J313_AGX_G2_ASC_OUTBOX_CTRL_OFFSET)
    *Value = fake->ReceiveIndex < fake->ReceiveCount
                 ? 0u
                 : APPLE_AGX_ASC_MAILBOX_EMPTY;
  else
    return 0u;
  return 1u;
}

static unsigned char FakeRead64(void *Context, unsigned int Offset,
                                unsigned long long *Value) {
  FAKE_SESSION_ASC *fake = Context;
  if (fake->ReceiveIndex >= fake->ReceiveCount)
    return 0u;
  if (Offset == J313_AGX_G2_ASC_OUTBOX0_OFFSET) {
    *Value = fake->ReceivePayload[fake->ReceiveIndex];
    return 1u;
  }
  if (Offset == J313_AGX_G2_ASC_OUTBOX1_OFFSET) {
    *Value = fake->ReceiveEndpoint[fake->ReceiveIndex++];
    return 1u;
  }
  return 0u;
}

static unsigned char FakeWrite32(void *Context, unsigned int Offset,
                                 unsigned int Value) {
  FAKE_SESSION_ASC *fake = Context;
  if (fake->FailWrite || fake->FailControlWrite ||
      Offset != J313_AGX_G2_ASC_CPU_CONTROL_OFFSET)
    return 0u;
  if (fake->StickyRun)
    Value |= fake->Control & APPLE_AGX_ASC_CPU_RUN;
  fake->Control = Value;
  return 1u;
}

static unsigned char FakeWrite64(void *Context, unsigned int Offset,
                                 unsigned long long Value) {
  FAKE_SESSION_ASC *fake = Context;
  if (fake->FailWrite)
    return 0u;
  if (Offset == J313_AGX_G2_ASC_INBOX0_OFFSET) {
    fake->PendingPayload = Value;
    return 1u;
  }
  if (Offset == J313_AGX_G2_ASC_INBOX1_OFFSET && fake->SendCount < 16u) {
    fake->SendPayload[fake->SendCount] = fake->PendingPayload;
    fake->SendEndpoint[fake->SendCount] = (unsigned int)Value;
    fake->SendCount++;
    return 1u;
  }
  return 0u;
}

static unsigned char FakePause(void *Context) {
  (void)Context;
  return 1u;
}

static APPLE_AGX_ASC_IO MakeIo(FAKE_SESSION_ASC *Fake) {
  APPLE_AGX_ASC_IO io;
  memset(&io, 0, sizeof(io));
  io.Context = Fake;
  io.NowMs = FakeNow;
  io.Read32 = FakeRead32;
  io.Read64 = FakeRead64;
  io.Write32 = FakeWrite32;
  io.Write64 = FakeWrite64;
  io.Pause = FakePause;
  return io;
}

static void Queue(FAKE_SESSION_ASC *Fake, unsigned long long Payload) {
  Fake->ReceivePayload[Fake->ReceiveCount] = Payload;
  Fake->ReceiveEndpoint[Fake->ReceiveCount] = 0u;
  Fake->ReceiveCount++;
}

static void QueueBoot(FAKE_SESSION_ASC *Fake) {
  Queue(Fake, 0x0010000000040001ULL);
  Queue(Fake, 0x0088000000000000ULL);
  Queue(Fake, 0x0070000000000020ULL);
  Queue(Fake, 0x00b0000000000020ULL);
}

static void TestBootAndStopAreExactAndBounded(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  QueueBoot(&fake);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.Running);
  assert(session.CpuReady);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  assert(fake.SendCount == 4u);
  assert(fake.SendPayload[0] == 0x0060000000000220ULL);
  assert(fake.SendPayload[1] == 0x0020000000040004ULL);
  assert(fake.SendPayload[2] == 0x0088000000000000ULL);
  assert(fake.SendPayload[3] == 0x00b0000000000020ULL);

  Queue(&fake, 0x00b0000000000010ULL);
  Queue(&fake, 0x0070000000000010ULL);
  assert(AppleAgxRtkitSessionStop(&session, &io, 200u) ==
         AppleAgxRtkitSessionResultOk);
  assert(!session.Running);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
  assert(fake.SendPayload[4] == 0x00b0000000000010ULL);
  assert(fake.SendPayload[5] == 0x0060000000000010ULL);
}

static void TestProtocolFailureClearsRun(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  Queue(&fake, 0x0010000000040001ULL);
  fake.ReceiveEndpoint[0] = 1u;
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultProtocolViolation);
  assert(session.ReceivedCount == 1u);
  assert(session.LastRxEndpoint == 1u);
  assert(session.LastRxPayload == 0x0010000000040001ULL);
  assert(!session.Running);
  assert(session.CpuReady);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
}

static void TestBootWaitsForCpuReadyBeforeSendingWake(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  fake.CpuStatus[0] = APPLE_AGX_ASC_CPU_STOPPED;
  fake.CpuStatus[1] = APPLE_AGX_ASC_CPU_RUNNING;
  fake.CpuStatusCount = 2u;
  QueueBoot(&fake);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.CpuStatusIndex == 2u);
  assert(session.CpuReady);
  assert(fake.SendCount == 4u);
}

static unsigned char FailRuntimeRead64(void *Context, unsigned int Offset,
                                       unsigned long long *Value) {
  (void)Context; (void)Offset; (void)Value;
  return 0u;
}

static void TestRuntimeDrainIsBoundedAndNeverPingsOrWaits(void) {
  FAKE_SESSION_ASC fake = {0};
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int drained, i, received, sends;
  unsigned long long now;
  QueueBoot(&fake); io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  fake.Now = 10000000u; now = fake.Now; sends = fake.SendCount;
  received = session.ReceivedCount;
  /* Runtime drain must not depend on clocks, sleeps or outgoing traffic. */
  io.NowMs = NULL; io.Pause = NULL; io.Write32 = NULL; io.Write64 = NULL;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 0u);
  for (i=0u; i<8u; ++i) {
    Queue(&fake, i == 0u ? 0x0040000000000000ULL : 0x0042000000000000ULL);
    fake.ReceiveEndpoint[i] = i == 0u ? 0u : 0x20u;
  }
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 3u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 3u);
  assert(fake.ReceiveIndex == 3u && session.ReceivedCount == received+3u);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 5u);
  assert(fake.ReceiveIndex == 8u && session.ReceivedCount == received+8u);
  assert(fake.SendCount == sends && fake.Now == now);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 0u, &drained) ==
         AppleAgxRtkitSessionResultInvalidArgument);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 65u, &drained) ==
         AppleAgxRtkitSessionResultInvalidArgument);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  Queue(&fake, 0x0043000000000000ULL); fake.ReceiveEndpoint[0] = 0x20u;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultProtocolViolation && drained == 1u);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  Queue(&fake, 0x0042000000000000ULL); fake.ReceiveEndpoint[0] = 0x20u;
  io.Read64 = FailRuntimeRead64;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultTransportFailed && drained == 0u);
  io.Read64 = FakeRead64;
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  Queue(&fake, 1ULL<<52u); fake.ReceiveEndpoint[0] = 1u;
  session.CrashlogReplySent = APPLE_AGX_RTKIT_TRUE;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultFirmwareCrashed && drained == 1u);
  assert(session.CrashlogCrashed && fake.SendCount == sends && fake.Now == now);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultFirmwareCrashed && drained == 0u);
}

static void TestHeartbeatRequiresExactManagementPong(void) {
  FAKE_SESSION_ASC fake = {0};
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  QueueBoot(&fake);
  Queue(&fake, 0x0042000000000000ULL);
  fake.ReceiveEndpoint[fake.ReceiveCount - 1u] = 0x20u;
  Queue(&fake, 0x0040000000000000ULL);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(AppleAgxRtkitSessionHeartbeat(&session, &io, 200u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.SendCount == 5u);
  assert(fake.SendEndpoint[4] == 0u);
  assert(fake.SendPayload[4] == 0x0030000000000000ULL);
  assert(session.ReceivedCount == 6u);
  assert(session.LastRxEndpoint == 0u);
  assert(session.LastRxPayload == 0x0040000000000000ULL);
  assert(session.Running && session.CpuReady);

  Queue(&fake, 0x0043000000000000ULL);
  fake.ReceiveEndpoint[fake.ReceiveCount - 1u] = 0x20u;
  assert(AppleAgxRtkitSessionHeartbeat(&session, &io, 300u) ==
         AppleAgxRtkitSessionResultProtocolViolation);
  assert(session.Running && session.CpuReady);

  Queue(&fake, 0x0030000000000000ULL);
  assert(AppleAgxRtkitSessionHeartbeat(&session, &io, 400u) ==
         AppleAgxRtkitSessionResultProtocolViolation);
  assert(session.Running && session.CpuReady);
}

static void TestHelloTimeoutPreservesMailboxSnapshots(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  fake.InboxControl[0] = 0x00000101u;
  fake.InboxControl[1] = 0x00000101u;
  fake.InboxControl[2] = 0x00100201u;
  fake.InboxControl[3] = 0x00010201u;
  fake.InboxControlCount = 4u;
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 8u) ==
         AppleAgxRtkitSessionResultTimeout);
  assert(session.InboxBeforeInitValid);
  assert(session.InboxAfterInitValid);
  assert(session.InboxAtFailureValid);
  assert(session.OutboxAtFailureValid);
  assert(session.InboxControlBeforeInit == 0x00000101u);
  assert(session.InboxControlAfterInit == 0x00100201u);
  assert(session.InboxControlAtFailure == 0x00010201u);
  assert(session.OutboxControlAtFailure == APPLE_AGX_ASC_MAILBOX_EMPTY);
}

static void TestStopCleanupFailurePreservesRetryState(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  QueueBoot(&fake);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);

  Queue(&fake, 0x00b0000000000010ULL);
  Queue(&fake, 0x0070000000000010ULL);
  fake.FailControlWrite = 1u;
  assert(AppleAgxRtkitSessionStop(&session, &io, 200u) ==
         AppleAgxRtkitSessionResultCleanupFailed);
  assert(session.Running);
  assert(AppleAgxRtkitBootIsReady(&session.Boot));
  assert(session.StopPhase == AppleAgxRtkitStopIopAcknowledged);

  fake.FailControlWrite = 0u;
  assert(AppleAgxRtkitSessionStop(&session, &io, 300u) ==
         AppleAgxRtkitSessionResultOk);
  assert(!session.Running);
}

static void TestStopResumesApAckWithoutReplayingRequest(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int sends_before_retry;

  memset(&fake, 0, sizeof(fake));
  QueueBoot(&fake);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);

  assert(AppleAgxRtkitSessionStop(&session, &io, 110u) ==
         AppleAgxRtkitSessionResultTimeout);
  assert(session.Running);
  assert(session.StopPhase == AppleAgxRtkitStopApRequested);
  sends_before_retry = fake.SendCount;

  Queue(&fake, 0x00b0000000000010ULL);
  Queue(&fake, 0x0070000000000010ULL);
  assert(AppleAgxRtkitSessionStop(&session, &io, 220u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.SendCount == sends_before_retry + 1u);
  assert(fake.SendPayload[sends_before_retry] == 0x0060000000000010ULL);
  assert(session.StopPhase == AppleAgxRtkitStopComplete);
  assert(!session.Running);
}

static void TestStopResumesIopAckWithoutReplayingEitherRequest(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int sends_before_retry;

  memset(&fake, 0, sizeof(fake));
  QueueBoot(&fake);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);

  Queue(&fake, 0x00b0000000000010ULL);
  assert(AppleAgxRtkitSessionStop(&session, &io, 115u) ==
         AppleAgxRtkitSessionResultTimeout);
  assert(session.Running);
  assert(session.StopPhase == AppleAgxRtkitStopIopRequested);
  sends_before_retry = fake.SendCount;

  Queue(&fake, 0x0070000000000010ULL);
  assert(AppleAgxRtkitSessionStop(&session, &io, 230u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.SendCount == sends_before_retry);
  assert(session.StopPhase == AppleAgxRtkitStopComplete);
  assert(!session.Running);
}

static void TestSplitBootDefersMailboxAndRetainsFailedRunOff(void) {
  FAKE_SESSION_ASC fake = {0};
  APPLE_AGX_ASC_IO io = MakeIo(&fake);
  APPLE_AGX_RTKIT_SESSION session;
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionStartCpuAndInitializeHandoff(
             &session, &io, NULL, 100u) == AppleAgxRtkitSessionResultOk);
  assert(session.Running && session.CpuReady);
  assert(fake.SendCount == 0u);
  fake.FailControlWrite = 1u;
  assert(AppleAgxRtkitSessionCompleteManagementBootstrap(&session, &io, 100u) ==
         AppleAgxRtkitSessionResultCleanupFailed);
  assert(session.Running);
  assert(fake.Control & APPLE_AGX_ASC_CPU_RUN);
  fake.FailControlWrite = 0u;
  assert(AppleAgxRtkitSessionStop(&session, &io, 200u) ==
         AppleAgxRtkitSessionResultOk);
  assert(!session.Running);
  assert(!(fake.Control & APPLE_AGX_ASC_CPU_RUN));
  assert(AppleAgxRtkitSessionStop(&session, &io, 200u) ==
         AppleAgxRtkitSessionResultOk);
}

static void QueueCrashlogBoot(FAKE_SESSION_ASC *fake,
                              unsigned long long request) {
  Queue(fake, 0x0010000000040001ULL);
  Queue(fake, 0x0088000000000003ULL);
  Queue(fake, request);
  fake->ReceiveEndpoint[2] = 1u;
}

static void TestCrashlogGrantUsesOnlyRegisteredUatBuffer(void) {
  FAKE_SESSION_ASC fake = {0};
  APPLE_AGX_ASC_IO io = MakeIo(&fake);
  APPLE_AGX_RTKIT_SESSION session;
  QueueCrashlogBoot(&fake, 0x0010200000000000ULL);
  Queue(&fake, 0x0070000000000020ULL);
  Queue(&fake, 0x00b0000000000020ULL);
  AppleAgxRtkitSessionInitialize(&session);
  session.CrashlogGpuAddress = 0xfa080000000ULL;
  session.CrashlogCapacityBytes = 0x4000u;
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.CrashlogReplySent && session.CrashlogRequestedBytes == 0x2000u);
  assert(fake.SendCount == 6u);
  assert(fake.SendEndpoint[5] == 1u);
  assert(fake.SendPayload[5] == 0x00104fa080000000ULL);
}

static void TestCrashlogRefusesUnbackedRequestsAndDetectsCrash(void) {
  unsigned int which;
  for (which = 0u; which != 7u; ++which) {
    FAKE_SESSION_ASC fake = {0};
    APPLE_AGX_ASC_IO io = MakeIo(&fake);
    APPLE_AGX_RTKIT_SESSION session;
    unsigned long long request = 0x0010200000000000ULL;
    if (which == 1u) request = 0x0010500000000000ULL;
    if (which == 2u) request = 0x0010200430000000ULL;
    if (which == 3u) request = 0x0010000000000000ULL;
    QueueCrashlogBoot(&fake, request);
    AppleAgxRtkitSessionInitialize(&session);
    session.CrashlogGpuAddress = which == 4u ? 0xfa080000001ULL :
        which == 5u ? 0x430000000ULL :
        which == 6u ? 0xffffffa080000000ULL : 0xfa080000000ULL;
    session.CrashlogCapacityBytes = which == 0u ? 0u : 0x4000u;
    assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
           AppleAgxRtkitSessionResultProtocolViolation);
    assert(!session.CrashlogReplySent && !session.Running);
    assert(fake.SendCount == 5u);
  }
  {
    FAKE_SESSION_ASC fake = {0};
    APPLE_AGX_ASC_IO io = MakeIo(&fake);
    APPLE_AGX_RTKIT_SESSION session;
    QueueCrashlogBoot(&fake, 0x0010200000000000ULL);
    Queue(&fake, 0x0010200430000000ULL);
    fake.ReceiveEndpoint[3] = 1u;
    AppleAgxRtkitSessionInitialize(&session);
    session.CrashlogGpuAddress = 0xfa080000000ULL;
    session.CrashlogCapacityBytes = 0x4000u;
    assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
           AppleAgxRtkitSessionResultFirmwareCrashed);
    assert(session.CrashlogCrashed && session.CrashlogReplySent);
    assert(!session.Running && fake.SendCount == 6u);
  }
}

static void BootFresh(FAKE_SESSION_ASC *fake, APPLE_AGX_ASC_IO *io,
                      APPLE_AGX_RTKIT_SESSION *session) {
  memset(fake, 0, sizeof(*fake));
  QueueBoot(fake);
  *io = MakeIo(fake);
  AppleAgxRtkitSessionInitialize(session);
  assert(AppleAgxRtkitSessionBoot(session, io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake->SendCount == 4u);
}

/* The four messages of a management boot: IOP 0x220, HELLO reply, EPMAP
 * reply, AP 0x20.  A second boot must send all of them again. */
static void AssertFullBootSent(const FAKE_SESSION_ASC *fake,
                               unsigned int first) {
  assert(fake->SendCount == first + 4u);
  assert(fake->SendPayload[first] == 0x0060000000000220ULL);
  assert(fake->SendPayload[first + 1u] == 0x0020000000040004ULL);
  assert(fake->SendPayload[first + 2u] == 0x0088000000000000ULL);
  assert(fake->SendPayload[first + 3u] == 0x00b0000000000020ULL);
}

/* Bug caught (design 3.3, apple_agx_rtkit_session.c start guard): an orderly
 * stop whose IOP ack never arrives leaves Running set and the stop phase
 * mid-way; every later start then returns InvalidState and nothing leads
 * out, so a TDR restart could never boot again.  Also caught: the orderly
 * path quietly clearing RUN on a firmware that did not acknowledge, which
 * would make hardware runs H1 (orderly) and H1b (forced) indistinguishable. */
static void TestIopAckTimeoutIsLeftOnlyByNamedForceThenFullBoot(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int sends;

  BootFresh(&fake, &io, &session);
  Queue(&fake, 0x00b0000000000010ULL);
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 115u) ==
         AppleAgxRtkitSessionResultTimeout);
  assert(session.Running);
  assert(session.StopPhase == AppleAgxRtkitStopIopRequested);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  sends = fake.SendCount;
  assert(sends == 6u);

  /* The half-stopped CPU is still running: a start is refused untouched. */
  assert(AppleAgxRtkitSessionStartCpuAndInitializeHandoff(
             &session, &io, NULL, 1000u) ==
         AppleAgxRtkitSessionResultInvalidState);
  assert(session.StopPhase == AppleAgxRtkitStopIopRequested);
  assert(fake.SendCount == sends);

  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  assert(!session.Running && !session.CpuReady);
  assert(session.StopPhase == AppleAgxRtkitStopComplete);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
  assert(fake.SendCount == sends);

  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueBoot(&fake);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 1000u) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.Running && session.CpuReady);
  assert(session.StopPhase == AppleAgxRtkitStopIdle);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  AssertFullBootSent(&fake, sends);
}

/* Bug caught: a second boot that inherits the first lifetime's session
 * state: a stale Ready boot machine (no HELLO/EPMAP handshake is run),
 * stale receive counters in the receipt, or the crash latch of the old
 * firmware making every drain of the new one report FirmwareCrashed. */
static void TestOrderlyStopThenSecondBootStartsACleanSession(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int drained;
  unsigned int cycle;

  BootFresh(&fake, &io, &session);
  for (cycle = 0u; cycle < 3u; ++cycle) {
    unsigned long long deadline = 1000u * (cycle + 1u);
    unsigned int sends;
    fake.ReceiveIndex = fake.ReceiveCount = 0u;
    Queue(&fake, 0x0042000000000000ULL);
    fake.ReceiveEndpoint[0] = 0x20u;
    assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
           AppleAgxRtkitSessionResultOk && drained == 1u);
    assert(session.ReceivedCount == 5u && session.LastRxEndpoint == 0x20u);

    fake.ReceiveIndex = fake.ReceiveCount = 0u;
    Queue(&fake, 0x00b0000000000010ULL);
    Queue(&fake, 0x0070000000000010ULL);
    sends = fake.SendCount;
    assert(AppleAgxRtkitSessionStopForRestart(&session, &io, deadline) ==
           AppleAgxRtkitSessionResultOk);
    assert(fake.SendCount == sends + 2u);
    assert(fake.SendPayload[sends] == 0x00b0000000000010ULL);
    assert(fake.SendPayload[sends + 1u] == 0x0060000000000010ULL);
    assert(!session.Running);
    assert(session.StopPhase == AppleAgxRtkitStopComplete);
    assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
    assert(!AppleAgxRtkitBootIsReady(&session.Boot));
    assert(session.Boot.NegotiatedVersion == 0u && !session.Boot.Begun);
    /* No mailbox traffic against a stopped CPU. */
    assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
           AppleAgxRtkitSessionResultInvalidState);
    assert(AppleAgxRtkitSessionHeartbeat(&session, &io, deadline) ==
           AppleAgxRtkitSessionResultInvalidState);

    fake.ReceiveIndex = fake.ReceiveCount = 0u;
    fake.SendCount = 0u;
    QueueBoot(&fake);
    assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL,
                                    deadline) == AppleAgxRtkitSessionResultOk);
    AssertFullBootSent(&fake, 0u);
    assert(session.Boot.NegotiatedVersion == 4u);
    assert(session.ReceivedCount == 4u);
    assert(session.LastRxEndpoint == 0u);
    assert(session.LastRxPayload == 0x00b0000000000020ULL);
    assert(session.StopPhase == AppleAgxRtkitStopIdle);
  }

  /* F2: the old lifetime crashed.  It cannot be stopped in order, and its
   * latch must not outlive the forced stop and the next boot. */
  session.CrashlogReplySent = APPLE_AGX_RTKIT_TRUE;
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  Queue(&fake, 1ULL << 52u);
  fake.ReceiveEndpoint[0] = 1u;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultFirmwareCrashed);
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.CrashlogCrashed);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  fake.SendCount = 0u;
  QueueBoot(&fake);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 9000u) ==
         AppleAgxRtkitSessionResultOk);
  AssertFullBootSent(&fake, 0u);
  assert(!session.CrashlogCrashed && !session.CrashlogReplySent);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 0u);
}

/* Bug caught: a forced stop that talks to the dead firmware (a mailbox
 * write, an ack wait, a clock read inside ResetFromTimeout), or one that
 * reports success while CPU_CONTROL still reads RUN, after which the KMD
 * would free memory the GPU coprocessor can still reach. */
static void TestForceStopSendsNothingAndProvesRunReadsZero(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned long long now;

  BootFresh(&fake, &io, &session);
  now = fake.Now;
  /* Anything but a CPU_CONTROL read/write would dereference NULL. */
  io.Write64 = NULL; io.Read64 = NULL; io.NowMs = NULL; io.Pause = NULL;

  fake.StickyRun = 1u;
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultCleanupFailed);
  assert(session.Running);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  fake.StickyRun = 0u;
  fake.FailControlWrite = 1u;
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultCleanupFailed);
  assert(session.Running);
  fake.FailControlWrite = 0u;

  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  assert(!session.Running);
  assert(session.StopPhase == AppleAgxRtkitStopComplete);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
  assert(fake.SendCount == 4u && fake.Now == now);
  /* Idempotent, and valid on a session that never started. */
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.SendCount == 4u && fake.Now == now);
  io = MakeIo(&fake);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueBoot(&fake);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 1000u) ==
         AppleAgxRtkitSessionResultOk);
  AssertFullBootSent(&fake, 4u);
}

/* Bug caught: the orderly restart stop reporting success without proof
 * (RUN still reads 1, so the "second boot" would run on a CPU that never
 * stopped), and the legacy handshake-free RUN-off of a half-booted session
 * being reachable through the orderly entry point. */
static void TestOrderlyRestartStopNeedsProofAndNeverForces(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  BootFresh(&fake, &io, &session);
  Queue(&fake, 0x00b0000000000010ULL);
  Queue(&fake, 0x0070000000000010ULL);
  fake.StickyRun = 1u;
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 1000u) ==
         AppleAgxRtkitSessionResultCleanupFailed);
  assert(session.Running);
  assert(AppleAgxRtkitSessionStartCpuAndInitializeHandoff(
             &session, &io, NULL, 1000u) ==
         AppleAgxRtkitSessionResultInvalidState);
  fake.StickyRun = 0u;
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);

  /* CPU started, management boot not run: not stoppable in order. */
  assert(AppleAgxRtkitSessionStartCpuAndInitializeHandoff(
             &session, &io, NULL, 2000u) == AppleAgxRtkitSessionResultOk);
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 2000u) ==
         AppleAgxRtkitSessionResultInvalidState);
  assert(session.Running);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  assert(AppleAgxRtkitSessionForceStop(&session, &io) ==
         AppleAgxRtkitSessionResultOk);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
}


static void QueueEp(FAKE_SESSION_ASC *Fake, unsigned long long Payload,
                    unsigned int Endpoint) {
  Queue(Fake, Payload);
  Fake->ReceiveEndpoint[Fake->ReceiveCount - 1u] = Endpoint;
}

/* EXP3038 (H1, first warm stop on hardware): the stop failed at once with
 * CleanupFailed while firmware traffic was live. Asahi Linux (rtkit.c: the
 * power-state waiters sleep on a completion while the RX work dispatches
 * every other endpoint normally) and m1n1 (rtkit.c rtkit_switch_power_state:
 * "unexpected message to non-system endpoint ... continue") both keep
 * waiting for the management power ack through unrelated messages. The
 * old WaitPower took the NEXT message and returned ProtocolViolation for
 * anything else: an endpoint-stop reply, a firmware event (ep 0x20/0x21),
 * a syslog message. */
static void TestStopWaitsThroughUnrelatedMessagesBeforeEachAck(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int sends;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueEp(&fake, 0x0042000000000000ULL, 0x20u);      /* firmware event */
  QueueEp(&fake, 0x0050000000200002ULL, 0u);         /* other management type */
  QueueEp(&fake, 0x0000000000001234ULL, 0x02u);      /* syslog */
  Queue(&fake, 0x00b0000000000010ULL);               /* AP ack */
  QueueEp(&fake, 0x0001000000000000ULL, 0x21u);      /* doorbell endpoint */
  QueueEp(&fake, 0x0042000000000001ULL, 0x20u);
  Queue(&fake, 0x0070000000000010ULL);               /* IOP ack */
  sends = fake.SendCount;
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 5000u) ==
         AppleAgxRtkitSessionResultOk);
  assert(fake.SendCount == sends + 2u);
  assert(fake.SendPayload[sends] == 0x00b0000000000010ULL);
  assert(fake.SendPayload[sends + 1u] == 0x0060000000000010ULL);
  assert(!session.Running && session.StopPhase == AppleAgxRtkitStopComplete);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
  assert(session.StopSkipped == 5u);
  assert(session.StopFirstSkippedEndpoint == 0x20u &&
         session.StopFirstSkippedPayload == 0x0042000000000000ULL);
}

/* m1n1 waits until the acknowledged state IS the target; an ack of another
 * state (a late reply to an earlier request) is not the answer. */
static void TestStopAckOfAnotherStateKeepsWaiting(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  Queue(&fake, 0x00b0000000000020ULL);               /* stale AP ack (ON) */
  Queue(&fake, 0x00b0000000000010ULL);
  Queue(&fake, 0x0070000000000220ULL);               /* stale IOP ack */
  Queue(&fake, 0x0070000000000010ULL);
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 5000u) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.StopSkipped == 2u);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
}

/* The deadline still bounds the wait: unrelated traffic and no ack is a
 * Timeout with the stop phase kept for a resume and RUN untouched. */
static void TestStopUnrelatedTrafficStillTimesOut(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int i;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  for (i = 0u; i < 6u; ++i)
    QueueEp(&fake, 0x0042000000000000ULL + i, 0x20u);
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, fake.Now + 40u) ==
         AppleAgxRtkitSessionResultTimeout);
  assert(session.Running);
  assert(session.StopPhase == AppleAgxRtkitStopApRequested);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
  assert(session.StopSkipped == 6u);
}

/* A crashlog message during the stop is the firmware dying: no further
 * wait, FirmwareCrashed, RUN untouched (the orderly stop never forces). */
static void TestStopCrashlogMessageIsFirmwareCrashed(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueEp(&fake, 0x0042000000000000ULL, 0x20u);
  QueueEp(&fake, 0x0010000000000000ULL, 1u);         /* crashlog */
  Queue(&fake, 0x00b0000000000010ULL);
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 5000u) ==
         AppleAgxRtkitSessionResultFirmwareCrashed);
  assert(session.Running);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) != 0u);
}


/* Asahi Linux rtkit.c (apple_rtkit_syslog_rx_log: every path ends with
 * apple_rtkit_send_message(rtk, APPLE_RTKIT_EP_SYSLOG, msg, ...); ioreport
 * 0x8 / 0xc: send the same msg back on EP_IOREPORT, "must be ACKed or the
 * co-processor will hang") and m1n1 rtkit.c:630-634 echo these system
 * messages, also while waiting for a power ack. A stop that swallowed one
 * could time out because the firmware waits for the reply. Syslog INIT and
 * other system messages get no reply (as in both references). */
static void TestStopEchoesSyslogLogAndIoreportUnknowns(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int sends;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueEp(&fake, 0x0050000000000007ULL, 0x02u);      /* syslog LOG (5) */
  QueueEp(&fake, 0x0080000000000000ULL, 0x04u);      /* ioreport 0x8 */
  QueueEp(&fake, 0x0080001000200030ULL, 0x02u);      /* syslog INIT (8): no reply */
  Queue(&fake, 0x00b0000000000010ULL);
  QueueEp(&fake, 0x00c0000000000005ULL, 0x04u);      /* ioreport 0xc */
  Queue(&fake, 0x0070000000000010ULL);
  sends = fake.SendCount;
  assert(AppleAgxRtkitSessionStopForRestart(&session, &io, 5000u) ==
         AppleAgxRtkitSessionResultOk);
  /* AP request, syslog echo, ioreport echo, IOP request, ioreport echo */
  assert(fake.SendCount == sends + 5u);
  assert(fake.SendPayload[sends] == 0x00b0000000000010ULL && fake.SendEndpoint[sends] == 0u);
  assert(fake.SendPayload[sends + 1u] == 0x0050000000000007ULL && fake.SendEndpoint[sends + 1u] == 2u);
  assert(fake.SendPayload[sends + 2u] == 0x0080000000000000ULL && fake.SendEndpoint[sends + 2u] == 4u);
  assert(fake.SendPayload[sends + 3u] == 0x0060000000000010ULL && fake.SendEndpoint[sends + 3u] == 0u);
  assert(fake.SendPayload[sends + 4u] == 0x00c0000000000005ULL && fake.SendEndpoint[sends + 4u] == 4u);
  assert(session.StopEchoed == 3u && session.StopSkipped == 1u);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);
}


/* Architect order 2026-11-28 (robustness row): the runtime drain answered
 * no system message and failed the scheduler closed on any syslog LOG or
 * ioreport 0x8/0xc, although the boot starts endpoints 1, 2, 3, 4, 8, 0xa.
 * As Linux rtkit.c and m1n1 rtkit.c:630-634 / 702-705 do, those are echoed
 * on their endpoint (non-blocking: a full inbox defers the echo to the next
 * drain), syslog INIT / buffer requests / unknown system types are counted
 * and skipped, a crashlog crash stays fatal, and unexpected traffic on a
 * non-system endpoint stays a protocol violation. */
static void TestRuntimeDrainAnswersSystemMessages(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;
  unsigned int drained, sends;

  BootFresh(&fake, &io, &session);
  fake.ReceiveIndex = fake.ReceiveCount = 0u; sends = fake.SendCount;
  QueueEp(&fake, 0x0042000000000000ULL, 0x20u);      /* event wake (routine) */
  QueueEp(&fake, 0x0050000000000007ULL, 0x02u);      /* syslog LOG -> echo */
  QueueEp(&fake, 0x0080001000200030ULL, 0x02u);      /* syslog INIT -> no reply */
  QueueEp(&fake, 0x0010000400000000ULL, 0x02u);      /* syslog buffer request -> skipped */
  QueueEp(&fake, 0x0080000000000000ULL, 0x04u);      /* ioreport 0x8 -> echo */
  QueueEp(&fake, 0x00c0000000000005ULL, 0x04u);      /* ioreport 0xc -> echo */
  QueueEp(&fake, 0x0300000000000000ULL, 0x08u);      /* oslog unknown -> skipped */
  QueueEp(&fake, 0x0000000000000001ULL, 0x03u);      /* debug -> skipped */
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 8u);
  assert(fake.SendCount == sends + 3u);
  assert(fake.SendPayload[sends] == 0x0050000000000007ULL && fake.SendEndpoint[sends] == 2u);
  assert(fake.SendPayload[sends + 1u] == 0x0080000000000000ULL && fake.SendEndpoint[sends + 1u] == 4u);
  assert(fake.SendPayload[sends + 2u] == 0x00c0000000000005ULL && fake.SendEndpoint[sends + 2u] == 4u);
  assert(session.RuntimeSystemSeen == 7u && session.RuntimeEchoed == 3u &&
         session.RuntimeSkippedBuffer == 1u && session.RuntimeSkippedOther == 3u &&
         session.RuntimeEchoPending == 0u && session.RuntimeEchoDropped == 0u);
  assert(session.RuntimeSeenByEndpoint[2] == 3u && session.RuntimeSeenByEndpoint[4] == 2u &&
         session.RuntimeSeenByEndpoint[8] == 1u && session.RuntimeSeenByEndpoint[3] == 1u);
  assert(session.RuntimeLastSystemEndpoint == 3u && session.RuntimeLastSystemPayload == 1ULL);

  /* A full inbox defers the echo to the next drain; nothing blocks. */
  fake.ReceiveIndex = fake.ReceiveCount = 0u; sends = fake.SendCount;
  QueueEp(&fake, 0x0050000000000009ULL, 0x02u);
  fake.InboxControl[0] = APPLE_AGX_ASC_MAILBOX_FULL; fake.InboxControlCount = 1u; fake.InboxControlIndex = 0u;
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 1u);
  assert(fake.SendCount == sends && session.RuntimeEchoPending == 1u);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultOk && drained == 0u);
  assert(fake.SendCount == sends + 1u && fake.SendPayload[sends] == 0x0050000000000009ULL &&
         fake.SendEndpoint[sends] == 2u && session.RuntimeEchoPending == 0u && session.RuntimeEchoed == 4u);

  /* Unexpected traffic on a non-system endpoint is still a violation. */
  fake.ReceiveIndex = fake.ReceiveCount = 0u;
  QueueEp(&fake, 0x0001000000000000ULL, 0x21u);
  assert(AppleAgxRtkitSessionDrainRuntime(&session, &io, 64u, &drained) ==
         AppleAgxRtkitSessionResultProtocolViolation);
}

/* Architect ruling 2026-11-28: the boot handler took every non-management,
 * non-crashlog message to AppleAgxRtkitBootHandle, which fails on any
 * endpoint other than 0, so a firmware that logs (syslog LOG / INIT), asks
 * for a syslog/ioreport/oslog buffer or sends ioreport 0x8/0xc before AP
 * power is acked would make the adapter fail to start. Both references
 * dispatch system endpoints during boot exactly as at runtime (Linux
 * rtkit.c rx work; m1n1 rtkit_recv handles syslog/ioreport/oslog inside
 * the boot loop). After the endpoint map, system messages take the same
 * classifier as the runtime drain: echo, or count and skip. */
static void TestBootAnswersSystemMessagesAfterEndpointMap(void) {
  FAKE_SESSION_ASC fake;
  APPLE_AGX_ASC_IO io;
  APPLE_AGX_RTKIT_SESSION session;

  memset(&fake, 0, sizeof(fake));
  Queue(&fake, 0x0010000000040001ULL);              /* HELLO */
  Queue(&fake, 0x008800000000001cULL);              /* endpoint map, last: syslog, debug, ioreport */
  QueueEp(&fake, 0x0010000400000000ULL, 0x02u);      /* syslog buffer request -> skipped */
  QueueEp(&fake, 0x0080001000200030ULL, 0x02u);      /* syslog INIT -> skipped */
  QueueEp(&fake, 0x0050000000000007ULL, 0x02u);      /* syslog LOG -> echo */
  QueueEp(&fake, 0x0080000000000000ULL, 0x04u);      /* ioreport 0x8 -> echo */
  QueueEp(&fake, 0x0010000200000000ULL, 0x04u);      /* ioreport buffer request -> skipped */
  QueueEp(&fake, 0x0000000000000001ULL, 0x03u);      /* debug -> skipped */
  Queue(&fake, 0x0070000000000020ULL);              /* IOP power ack */
  Queue(&fake, 0x00b0000000000020ULL);              /* AP power ack */
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultOk);
  assert(session.Running && AppleAgxRtkitBootIsReady(&session.Boot));
  /* wake, HELLO ack, map ack, start 2/3/4, AP power, then the two echoes */
  assert(fake.SendCount == 9u);
  assert(fake.SendPayload[0] == 0x0060000000000220ULL);
  assert(fake.SendPayload[1] == 0x0020000000040004ULL);
  assert(fake.SendPayload[2] == 0x0088000000000000ULL);
  assert(fake.SendPayload[3] == 0x0050000200000002ULL && fake.SendPayload[4] == 0x0050000300000002ULL &&
         fake.SendPayload[5] == 0x0050000400000002ULL);
  assert(fake.SendPayload[6] == 0x00b0000000000020ULL);
  assert(fake.SendPayload[7] == 0x0050000000000007ULL && fake.SendEndpoint[7] == 2u);
  assert(fake.SendPayload[8] == 0x0080000000000000ULL && fake.SendEndpoint[8] == 4u);
  assert(session.BootSystemSeen == 6u && session.RuntimeSystemSeen == 6u &&
         session.RuntimeEchoed == 2u && session.RuntimeSkippedBuffer == 2u &&
         session.RuntimeSkippedOther == 2u);
  assert(session.RuntimeSeenByEndpoint[2] == 3u && session.RuntimeSeenByEndpoint[4] == 2u &&
         session.RuntimeSeenByEndpoint[3] == 1u);

  /* Before the endpoint map no system endpoint is started: still a violation. */
  memset(&fake, 0, sizeof(fake));
  Queue(&fake, 0x0010000000040001ULL);
  QueueEp(&fake, 0x0050000000000007ULL, 0x02u);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultProtocolViolation);
  assert((fake.Control & APPLE_AGX_ASC_CPU_RUN) == 0u);

  /* A non-system endpoint during boot is still a violation. */
  memset(&fake, 0, sizeof(fake));
  Queue(&fake, 0x0010000000040001ULL);
  Queue(&fake, 0x0088000000000000ULL);
  QueueEp(&fake, 0x0001000000000000ULL, 0x21u);
  io = MakeIo(&fake);
  AppleAgxRtkitSessionInitialize(&session);
  assert(AppleAgxRtkitSessionBoot(&session, &io, NULL, NULL, NULL, 100u) ==
         AppleAgxRtkitSessionResultProtocolViolation);
}

int main(void) {
  TestBootAnswersSystemMessagesAfterEndpointMap();
  TestRuntimeDrainAnswersSystemMessages();
  TestStopEchoesSyslogLogAndIoreportUnknowns();
  TestStopWaitsThroughUnrelatedMessagesBeforeEachAck();
  TestStopAckOfAnotherStateKeepsWaiting();
  TestStopUnrelatedTrafficStillTimesOut();
  TestStopCrashlogMessageIsFirmwareCrashed();
  TestCrashlogRefusesUnbackedRequestsAndDetectsCrash();
  TestCrashlogGrantUsesOnlyRegisteredUatBuffer();
  TestSplitBootDefersMailboxAndRetainsFailedRunOff();
  TestBootAndStopAreExactAndBounded();
  TestProtocolFailureClearsRun();
  TestBootWaitsForCpuReadyBeforeSendingWake();
  TestRuntimeDrainIsBoundedAndNeverPingsOrWaits();
  TestHeartbeatRequiresExactManagementPong();
  TestHelloTimeoutPreservesMailboxSnapshots();
  TestStopCleanupFailurePreservesRetryState();
  TestStopResumesApAckWithoutReplayingRequest();
  TestStopResumesIopAckWithoutReplayingEitherRequest();
  TestIopAckTimeoutIsLeftOnlyByNamedForceThenFullBoot();
  TestOrderlyStopThenSecondBootStartsACleanSession();
  TestForceStopSendsNothingAndProvesRunReadsZero();
  TestOrderlyRestartStopNeedsProofAndNeverForces();
  return 0;
}
