#include "apple_agx_brightness.h"
#include "apple_agx_scanout.h"

#include <stdio.h>
#include <string.h>

/* C1 brightness, pure mapping + coalescing + broker client.  Catches: a
 * level that maps below the visible floor (0 must stay lit) or above the
 * ceiling, a non-monotonic slider, a newer request lost or an older one sent
 * after BUSY, two broker requests in flight, a brightness register touched
 * on a broker without CAP_BRIGHTNESS, and a stored request mistaken for a
 * pending swap (or the reverse). */

static unsigned int Failures;

#define CHECK(Condition)                                                      \
  do {                                                                        \
    if (!(Condition)) {                                                       \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,       \
              #Condition);                                                    \
      ++Failures;                                                             \
    }                                                                         \
  } while (0)

/* The broker's 4..420 nits with the floor raised to 2 % of the maximum. */
static const APPLE_AGX_BRIGHTNESS_RANGE J313 = {8400u, 420000u};

static void TestMapping(void) {
  APPLE_AGX_BRIGHTNESS_RANGE bad = {0u, 420000u};
  APPLE_AGX_BRIGHTNESS_RANGE inverted = {5000u, 4000u};
  APPLE_AGX_BRIGHTNESS_U32 previous = 0u;
  unsigned int level;

  CHECK(AppleAgxBrightnessRangeValid(&J313));
  CHECK(!AppleAgxBrightnessRangeValid(&bad));
  CHECK(!AppleAgxBrightnessRangeValid(&inverted));
  CHECK(!AppleAgxBrightnessRangeValid((void *)0));
  CHECK(AppleAgxBrightnessPercentToMillinits(&bad, 50u) == 0u);
  {
    APPLE_AGX_BRIGHTNESS_RANGE panel = {4000u, 420000u};
    APPLE_AGX_BRIGHTNESS_RANGE bright = {20000u, 420000u};
    AppleAgxBrightnessRangeVisible(&panel);
    AppleAgxBrightnessRangeVisible(&bright);
    AppleAgxBrightnessRangeVisible(&bad);
    CHECK(panel.MinMnits == 8400u && panel.MaxMnits == 420000u);
    CHECK(bright.MinMnits == 20000u && bad.MinMnits == 0u);
  }
  /* Floor and ceiling: 0 is the floor too, never off. */
  CHECK(AppleAgxBrightnessPercentToMillinits(&J313, 0u) == 8400u);
  CHECK(AppleAgxBrightnessPercentToMillinits(&J313, 1u) == 8400u);
  CHECK(AppleAgxBrightnessPercentToMillinits(&J313, 100u) == 420000u);
  CHECK(AppleAgxBrightnessPercentToMillinits(&J313, 101u) == 420000u);
  CHECK(AppleAgxBrightnessPercentToMillinits(&J313, 255u) == 420000u);
  /* Strictly increasing over every level, and the inverse at each level. */
  for (level = 1u; level <= 100u; ++level) {
    APPLE_AGX_BRIGHTNESS_U32 mnits = AppleAgxBrightnessPercentToMillinits(
        &J313, (APPLE_AGX_BRIGHTNESS_U8)level);
    CHECK(mnits >= J313.MinMnits && mnits <= J313.MaxMnits);
    if (level != 1u)
      CHECK(mnits > previous);
    previous = mnits;
    CHECK(AppleAgxBrightnessMillinitsToPercent(&J313, mnits) == level);
  }
  /* Values outside the range map to the end levels. */
  CHECK(AppleAgxBrightnessMillinitsToPercent(&J313, 0u) == 1u);
  CHECK(AppleAgxBrightnessMillinitsToPercent(&J313, 0xffffffffu) == 100u);
  /* The pre-C1 default (99 nits) is a mid level. */
  CHECK(AppleAgxBrightnessMillinitsToPercent(&J313, 99000u) == 47u);
  CHECK(AppleAgxBrightnessClamp(&J313, 0u) == 8400u);
  CHECK(AppleAgxBrightnessClamp(&J313, 500000u) == 420000u);
  CHECK(AppleAgxBrightnessClamp(&J313, 77000u) == 77000u);
}

static void TestCoalescing(void) {
  APPLE_AGX_BRIGHTNESS_COALESCER state;
  APPLE_AGX_BRIGHTNESS_U32 mnits = 0u;

  AppleAgxBrightnessCoalescerInit(&state, 99000u);
  /* Nothing to send. */
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessRequest(&state, 99000u);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  /* One in flight; requests meanwhile coalesce to the newest. */
  AppleAgxBrightnessRequest(&state, 10000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 10000u);
  AppleAgxBrightnessRequest(&state, 20000u);
  AppleAgxBrightnessRequest(&state, 30000u);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessComplete(&state);
  CHECK(state.Applied == 10000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 30000u);
  /* BUSY: nothing was queued; the newest value goes next time. */
  AppleAgxBrightnessRequest(&state, 40000u);
  AppleAgxBrightnessBusy(&state);
  CHECK(state.BusyRetries == 1u && !state.InFlightValid);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 40000u);
  AppleAgxBrightnessComplete(&state);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  /* Back to the applied value while one is in flight: still re-sent. */
  AppleAgxBrightnessRequest(&state, 50000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 50000u);
  AppleAgxBrightnessRequest(&state, 40000u);
  CHECK(state.Dirty);
  AppleAgxBrightnessComplete(&state);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 40000u);
  /* Busy: nothing was queued, so the newest value is still owed. */
  AppleAgxBrightnessBusy(&state);
  CHECK(state.Dirty);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 40000u);
  AppleAgxBrightnessComplete(&state);
  CHECK(!state.Dirty && state.Applied == 40000u);
  /* Failure: dropped, no automatic retry. */
  AppleAgxBrightnessRequest(&state, 60000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessFail(&state);
  CHECK(state.Failures == 1u);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessRequest(&state, 60000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 60000u);
  /* The broker may hold a failed swap's value: going back to the value before
   * it is sent, not taken for already applied. */
  AppleAgxBrightnessFail(&state);
  AppleAgxBrightnessRequest(&state, 40000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 40000u);
  AppleAgxBrightnessComplete(&state);
  /* A newer value came during the failed swap: sent once, and a failure of
   * that one ends it.  Back to the failed value: dropped like it. */
  AppleAgxBrightnessRequest(&state, 70000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 70000u);
  AppleAgxBrightnessRequest(&state, 80000u);
  AppleAgxBrightnessFail(&state);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits) && mnits == 80000u);
  AppleAgxBrightnessFail(&state);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessRequest(&state, 70000u);
  CHECK(AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessRequest(&state, 80000u);
  AppleAgxBrightnessRequest(&state, 70000u);
  AppleAgxBrightnessFail(&state);
  CHECK(!AppleAgxBrightnessTakeSubmission(&state, &mnits));
  AppleAgxBrightnessFail(&state); /* nothing in flight: ignored */
  CHECK(!state.Dirty && state.Failures == 5u);
  /* Completion / busy without anything in flight are ignored. */
  AppleAgxBrightnessComplete(&state);
  AppleAgxBrightnessComplete(&state);
  CHECK(state.Completions == 5u);
}

/* ---- fake broker page (state machine of m1n1 gpu/c1-brightness) ---- */

typedef struct _FAKE {
  APPLE_AGX_SCANOUT_U32 Caps;
  APPLE_AGX_SCANOUT_U32 State;
  APPLE_AGX_SCANOUT_U32 Result;
  APPLE_AGX_SCANOUT_U32 Range;
  APPLE_AGX_SCANOUT_U32 Staged;
  APPLE_AGX_SCANOUT_U32 Target;
  APPLE_AGX_SCANOUT_U32 Applied;
  APPLE_AGX_SCANOUT_U32 IrqStatus;
  APPLE_AGX_SCANOUT_U32 ForceBusy;
  APPLE_AGX_SCANOUT_U64 Receipt;
  APPLE_AGX_SCANOUT_U64 Latched;
  APPLE_AGX_SCANOUT_U64 AppliedSequence;
  APPLE_AGX_SCANOUT_U64 RequestSequence;
  APPLE_AGX_SCANOUT_U32 Dark;
  /* The service runs beside the guest: when this counts down to 0 at a
   * register read, the pending swap ends first (EndFailed: with a failure). */
  APPLE_AGX_SCANOUT_U32 EndAtRead;
  APPLE_AGX_SCANOUT_U32 EndFailed;
  APPLE_AGX_SCANOUT_U32 Commands;
  APPLE_AGX_SCANOUT_U64 Matrix[APPLE_AGX_SCANOUT_COLOR_ENTRIES];
  APPLE_AGX_SCANOUT_U32 Violations; /* C1 access without the bit */
} FAKE;

static FAKE Fake;
static void FakeProgress(void);

static APPLE_AGX_SCANOUT_BOOL C1Register(APPLE_AGX_SCANOUT_U32 Reg) {
  if (Reg >= APPLE_AGX_SCANOUT_REG_COLOR_MATRIX)
    return (Fake.Caps & APPLE_AGX_SCANOUT_CAP_COLOR_MATRIX) != 0u
               ? APPLE_AGX_SCANOUT_TRUE
               : (++Fake.Violations, APPLE_AGX_SCANOUT_FALSE);
  if (Reg >= APPLE_AGX_SCANOUT_REG_TARGET_MNITS &&
      (Fake.Caps & APPLE_AGX_SCANOUT_CAP_BRIGHTNESS) == 0u) {
    ++Fake.Violations;
    return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_U64 FakeNow(void *Context) {
  (void)Context;
  return 0ULL;
}

static APPLE_AGX_SCANOUT_BOOL FakeRead32(void *Context,
                                         APPLE_AGX_SCANOUT_U32 Offset,
                                         APPLE_AGX_SCANOUT_U32 *Value) {
  APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  if (!C1Register(reg))
    return APPLE_AGX_SCANOUT_FALSE;
  FakeProgress();
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_COLOR_STATUS:
    *Value = APPLE_AGX_SCANOUT_COLOR_REFUSED; break;
  case APPLE_AGX_SCANOUT_REG_COLOR_RETURN: *Value = 5u; break;
  case APPLE_AGX_SCANOUT_REG_MAGIC: *Value = APPLE_AGX_SCANOUT_MAGIC; break;
  case APPLE_AGX_SCANOUT_REG_ABI_VERSION:
    *Value = APPLE_AGX_SCANOUT_ABI_VERSION_V2; break;
  case APPLE_AGX_SCANOUT_REG_CAPABILITIES: *Value = Fake.Caps; break;
  case APPLE_AGX_SCANOUT_REG_STATE: *Value = Fake.State; break;
  case APPLE_AGX_SCANOUT_REG_RESULT: *Value = Fake.Result; break;
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS: *Value = Fake.IrqStatus; break;
  case APPLE_AGX_SCANOUT_REG_TARGET_MNITS: *Value = Fake.Target; break;
  case APPLE_AGX_SCANOUT_REG_APPLIED_MNITS: *Value = Fake.Applied; break;
  case APPLE_AGX_SCANOUT_REG_BRIGHTNESS_RANGE: *Value = Fake.Range; break;
  case APPLE_AGX_SCANOUT_REG_BOOT_MNITS: *Value = 0u; break;
  default: return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL FakeRead64(void *Context,
                                         APPLE_AGX_SCANOUT_U32 Offset,
                                         APPLE_AGX_SCANOUT_U64 *Value) {
  APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  FakeProgress();
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_RECEIPT_SEQUENCE: *Value = Fake.Receipt; break;
  case APPLE_AGX_SCANOUT_REG_APPLIED_SEQUENCE:
    *Value = Fake.AppliedSequence; break;
  case APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE: *Value = Fake.Latched; break;
  default: return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static void FakeSetBrightness(void) {
  APPLE_AGX_SCANOUT_U32 target = Fake.Staged < 4000u ? 4000u
                                 : Fake.Staged > 420000u ? 420000u
                                                         : Fake.Staged;
  if (Fake.ForceBusy || Fake.State == APPLE_AGX_SCANOUT_STATE_PENDING) {
    Fake.Result = APPLE_AGX_SCANOUT_BROKER_BUSY;
    return;
  }
  Fake.Result = APPLE_AGX_SCANOUT_BROKER_OK;
  Fake.Target = target;
  if (Fake.State == APPLE_AGX_SCANOUT_STATE_ACTIVE && !Fake.Dark) {
    Fake.State = APPLE_AGX_SCANOUT_STATE_PENDING;
    return; /* receipt and latch later */
  }
  Fake.Receipt = Fake.RequestSequence;
}

static APPLE_AGX_SCANOUT_BOOL FakeWrite32(void *Context,
                                          APPLE_AGX_SCANOUT_U32 Offset,
                                          APPLE_AGX_SCANOUT_U32 Value) {
  APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  if (!C1Register(reg))
    return APPLE_AGX_SCANOUT_FALSE;
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS:
    Fake.IrqStatus &= ~(Value & APPLE_AGX_SCANOUT_IRQ_MASK);
    break;
  case APPLE_AGX_SCANOUT_REG_TARGET_MNITS: Fake.Staged = Value; break;
  case APPLE_AGX_SCANOUT_REG_COMMAND:
    ++Fake.Commands;
    if (Value == APPLE_AGX_SCANOUT_CMD_SET_BRIGHTNESS &&
        (Fake.Caps & APPLE_AGX_SCANOUT_CAP_BRIGHTNESS) != 0u)
      FakeSetBrightness();
    else if (Value == APPLE_AGX_SCANOUT_CMD_SET_COLOR_MATRIX &&
             (Fake.Caps & APPLE_AGX_SCANOUT_CAP_COLOR_MATRIX) != 0u) {
      Fake.Result = APPLE_AGX_SCANOUT_BROKER_OK;
      Fake.Receipt = Fake.RequestSequence;
    } else {
      Fake.Result = APPLE_AGX_SCANOUT_BROKER_INVALID_COMMAND;
      Fake.Receipt = Fake.RequestSequence;
    }
    break;
  default: return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL FakeWrite64(void *Context,
                                          APPLE_AGX_SCANOUT_U32 Offset,
                                          APPLE_AGX_SCANOUT_U64 Value) {
  const APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  if (reg >= APPLE_AGX_SCANOUT_REG_COLOR_MATRIX &&
      reg < APPLE_AGX_SCANOUT_REG_COLOR_STATUS) {
    if (!C1Register(reg))
      return APPLE_AGX_SCANOUT_FALSE;
    Fake.Matrix[(reg - APPLE_AGX_SCANOUT_REG_COLOR_MATRIX) / 8u] = Value;
    return APPLE_AGX_SCANOUT_TRUE;
  }
  if (Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET !=
      APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE)
    return APPLE_AGX_SCANOUT_FALSE;
  Fake.RequestSequence = Value;
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL FakePause(void *Context) {
  (void)Context;
  return APPLE_AGX_SCANOUT_TRUE;
}

/* The service applied and DCP latched the pending brightness swap. */
static void FakeLatch(void) {
  Fake.State = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  Fake.Receipt = Fake.RequestSequence;
  Fake.AppliedSequence = Fake.RequestSequence;
  Fake.Latched = Fake.RequestSequence;
  Fake.Applied = Fake.Target;
  Fake.IrqStatus |= APPLE_AGX_SCANOUT_IRQ_LATCHED;
}

/* hv_agx_scanout_broker_complete_present with a failure: one step under the
 * broker's lock, APPLIED_SEQUENCE keeps the swap before. */
static void FakeFail(void) {
  Fake.State = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  Fake.Receipt = Fake.RequestSequence;
  Fake.Result = APPLE_AGX_SCANOUT_BROKER_PRESENT_FAILED;
  Fake.IrqStatus |= APPLE_AGX_SCANOUT_IRQ_ERROR;
}

static void FakeProgress(void) {
  if (Fake.State != APPLE_AGX_SCANOUT_STATE_PENDING || Fake.EndAtRead == 0u ||
      --Fake.EndAtRead != 0u)
    return;
  if (Fake.EndFailed)
    FakeFail();
  else
    FakeLatch();
}

static void Boot(APPLE_AGX_SCANOUT_CLIENT *Client, APPLE_AGX_SCANOUT_U32 Caps,
                 APPLE_AGX_SCANOUT_U32 State) {
  APPLE_AGX_SCANOUT_IO io;
  memset(&Fake, 0, sizeof(Fake));
  Fake.Caps = Caps;
  Fake.State = State;
  Fake.Range = 4u | (420u << 16u);
  Fake.Target = 99000u;
  memset(&io, 0, sizeof(io));
  io.NowMs = FakeNow;
  io.Read32 = FakeRead32;
  io.Read64 = FakeRead64;
  io.Write32 = FakeWrite32;
  io.Write64 = FakeWrite64;
  io.Pause = FakePause;
  CHECK(AppleAgxScanoutInitialize(Client, &io, 1ULL, 4u) == AppleAgxScanoutOk);
  CHECK(AppleAgxScanoutQualify(Client) == AppleAgxScanoutOk);
}

#define V2_CAPS APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES

static void TestClientWithoutCapability(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_BRIGHTNESS info;
  APPLE_AGX_SCANOUT_U64 sequence = 7ULL;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_TRUE;

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_TWO_LAYERS,
       APPLE_AGX_SCANOUT_STATE_ACTIVE);
  CHECK(!AppleAgxScanoutBrightnessAdvertised(&client));
  CHECK(AppleAgxScanoutReadBrightness(&client, &info) ==
        AppleAgxScanoutMissingCapabilities);
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 50000u, &sequence,
                                          &pending) ==
        AppleAgxScanoutMissingCapabilities);
  CHECK(sequence == 0ULL && !pending);
  CHECK(Fake.Violations == 0u && Fake.Commands == 0u);
  /* V1 broker with the bit: still not advertised to this client. */
  Boot(&client, APPLE_AGX_SCANOUT_REQUIRED_CAPABILITIES |
                    APPLE_AGX_SCANOUT_CAP_BRIGHTNESS,
       APPLE_AGX_SCANOUT_STATE_READY);
  CHECK(!AppleAgxScanoutBrightnessAdvertised(&client));
}

static void TestClientStoredAndPending(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_BRIGHTNESS info;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 latched = 0ULL;
  APPLE_AGX_SCANOUT_U32 irq = 0u;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_TRUE;

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_BRIGHTNESS,
       APPLE_AGX_SCANOUT_STATE_READY);
  CHECK(AppleAgxScanoutBrightnessAdvertised(&client));
  CHECK(AppleAgxScanoutReadBrightness(&client, &info) == AppleAgxScanoutOk);
  CHECK(info.MinMnits == 4000u && info.MaxMnits == 420000u);
  CHECK(info.TargetMnits == 99000u && info.AppliedMnits == 0u);
  /* READY: stored at once, no swap, nothing outstanding. */
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 30000u, &sequence,
                                          &pending) == AppleAgxScanoutOk);
  CHECK(!pending && sequence != 0ULL && !client.PresentPending);
  CHECK(Fake.Target == 30000u);
  /* ACTIVE: one swap pending until its latch. */
  Fake.State = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 60000u, &sequence,
                                          &pending) == AppleAgxScanoutOk);
  CHECK(pending && client.PresentPending &&
        client.PendingPresentSequence == sequence);
  /* A second request (or a present) while it is outstanding: Busy, no MMIO
   * command. */
  {
    APPLE_AGX_SCANOUT_U32 commands = Fake.Commands;
    APPLE_AGX_SCANOUT_U64 second = 0ULL;
    CHECK(AppleAgxScanoutQueueSetBrightness(&client, 70000u, &second,
                                            &pending) == AppleAgxScanoutBusy);
    CHECK(Fake.Commands == commands && second == 0ULL && !pending);
  }
  /* The latch completes it exactly like a present. */
  FakeLatch();
  CHECK(AppleAgxScanoutConsumeInterrupt(&client, &irq, &latched) ==
        AppleAgxScanoutOk);
  CHECK(latched == sequence && !client.PresentPending);
  CHECK(AppleAgxScanoutReadBrightness(&client, &info) == AppleAgxScanoutOk);
  CHECK(info.AppliedMnits == 60000u);
  /* Broker BUSY (its last swap not latched yet): Busy, not a refusal. */
  Fake.ForceBusy = 1u;
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 80000u, &sequence,
                                          &pending) == AppleAgxScanoutBusy);
  CHECK(!pending && !client.PresentPending);
  Fake.ForceBusy = 0u;
  /* Broker PENDING read before the command: Busy without a command. */
  Fake.State = APPLE_AGX_SCANOUT_STATE_PENDING;
  {
    APPLE_AGX_SCANOUT_U32 commands = Fake.Commands;
    CHECK(AppleAgxScanoutQueueSetBrightness(&client, 80000u, &sequence,
                                            &pending) == AppleAgxScanoutBusy);
    CHECK(Fake.Commands == commands);
  }
  Fake.State = APPLE_AGX_SCANOUT_STATE_FAILED;
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 80000u, &sequence,
                                          &pending) ==
        AppleAgxScanoutNotQualified);
  /* An empty or inverted range is refused. */
  Fake.Range = 0u;
  CHECK(AppleAgxScanoutReadBrightness(&client, &info) ==
        AppleAgxScanoutInconsistentReceipt);
  Fake.Range = 420u | (4u << 16u);
  CHECK(AppleAgxScanoutReadBrightness(&client, &info) ==
        AppleAgxScanoutInconsistentReceipt);
  CHECK(Fake.Violations == 0u);
}

/* A dark panel (m1n1 display/bright-power-mark): ACTIVE, yet stored. */
static void TestClientStoredWhileDark(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 latched = 0ULL;
  APPLE_AGX_SCANOUT_U32 irq = 0u;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_TRUE;

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_BRIGHTNESS,
       APPLE_AGX_SCANOUT_STATE_ACTIVE);
  Fake.Dark = 1u;
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 60000u, &sequence,
                                          &pending) == AppleAgxScanoutOk);
  CHECK(!pending && sequence != 0ULL && !client.PresentPending);
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 70000u, &sequence,
                                          &pending) == AppleAgxScanoutOk);
  CHECK(!pending && !client.PresentPending && Fake.Target == 70000u);
  /* Lit again: a swap, as ever. */
  Fake.Dark = 0u;
  CHECK(AppleAgxScanoutQueueSetBrightness(&client, 80000u, &sequence,
                                          &pending) == AppleAgxScanoutOk);
  CHECK(pending && client.PresentPending);
  FakeLatch();
  CHECK(AppleAgxScanoutConsumeInterrupt(&client, &irq, &latched) ==
        AppleAgxScanoutOk);
  CHECK(latched == sequence && !client.PresentPending);
}

/* A real swap that ends while its command is still being read back is a swap:
 * its interrupt is on the way, latched or failed. */
static void TestClientSwapEndsDuringTheCommand(void) {
  APPLE_AGX_SCANOUT_U32 failed;
  APPLE_AGX_SCANOUT_U32 read;

  for (failed = 0u; failed < 2u; ++failed)
    for (read = 2u; read < 6u; ++read) {
      APPLE_AGX_SCANOUT_CLIENT client;
      APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
      APPLE_AGX_SCANOUT_U64 ended = 0ULL;
      APPLE_AGX_SCANOUT_U32 broker = 0u;
      APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;

      Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_BRIGHTNESS,
           APPLE_AGX_SCANOUT_STATE_ACTIVE);
      Fake.EndAtRead = read; /* 1 is RESULT, 2 RECEIPT_SEQUENCE */
      Fake.EndFailed = failed;
      CHECK(AppleAgxScanoutQueueSetBrightness(&client, 60000u, &sequence,
                                              &pending) == AppleAgxScanoutOk);
      CHECK(pending && client.PresentPending &&
            client.PendingPresentSequence == sequence);
      if (Fake.State == APPLE_AGX_SCANOUT_STATE_PENDING)
        continue; /* fewer reads than that */
      if (failed) {
        CHECK(AppleAgxScanoutTakePresentFailure(&client, &ended, &broker) ==
              AppleAgxScanoutOk);
        CHECK(broker == APPLE_AGX_SCANOUT_BROKER_PRESENT_FAILED);
      } else {
        CHECK(AppleAgxScanoutConsumeInterrupt(&client, &broker, &ended) ==
              AppleAgxScanoutOk);
      }
      CHECK(ended == sequence && !client.PresentPending);
    }
}

static void TestAbiValues(void) {
  CHECK(APPLE_AGX_SCANOUT_CAP_BRIGHTNESS == 0x1000u);
  CHECK(APPLE_AGX_SCANOUT_REG_TARGET_MNITS == APPLE_AGX_SCANOUT_V3_MMIO_SIZE);
  CHECK(APPLE_AGX_SCANOUT_REG_BOOT_MNITS + 4u ==
        APPLE_AGX_SCANOUT_BRIGHTNESS_MMIO_SIZE);
  CHECK(APPLE_AGX_SCANOUT_CMD_SET_BRIGHTNESS == 5u);
  /* The window ends before the retained-root window (AGX_RR_OFFSET 0x600). */
  CHECK(APPLE_AGX_SCANOUT_MMIO_OFFSET + APPLE_AGX_SCANOUT_BRIGHTNESS_MMIO_SIZE <=
        0x600u);
}

/* Catches: a test value that blacks the panel, channel order, and MMIO or a
 * swap without the capability or outside READY. */
static void TestColorMatrix(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_U64 m[APPLE_AGX_SCANOUT_COLOR_ENTRIES];
  APPLE_AGX_SCANOUT_U32 status = 0u, ret = 0u;

  CHECK(!AppleAgxScanoutColorTestMatrix(0u, m));
  CHECK(m[0] == 1ULL << 32 && m[4] == 1ULL << 32 && m[8] == 1ULL << 32 &&
        m[1] == 0ULL && m[3] == 0ULL);
  CHECK(AppleAgxScanoutColorTestMatrix(0x00ff3201u, m));
  CHECK(m[0] == 1ULL << 32 && m[4] == 1ULL << 31 && m[8] == 1ULL << 30);
  CHECK(APPLE_AGX_SCANOUT_REG_COLOR_MATRIX + 72u ==
        APPLE_AGX_SCANOUT_REG_COLOR_STATUS);

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_BRIGHTNESS,
       APPLE_AGX_SCANOUT_STATE_READY);
  CHECK(AppleAgxScanoutStoreColorMatrix(&client, m) ==
        AppleAgxScanoutMissingCapabilities);
  CHECK(AppleAgxScanoutReadColorStatus(&client, &status, &ret) ==
        AppleAgxScanoutMissingCapabilities);
  CHECK(Fake.Violations == 0u && Fake.Commands == 0u);

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_COLOR_MATRIX,
       APPLE_AGX_SCANOUT_STATE_ACTIVE);
  CHECK(AppleAgxScanoutStoreColorMatrix(&client, m) == AppleAgxScanoutBusy);
  CHECK(Fake.Commands == 0u);
  Fake.State = APPLE_AGX_SCANOUT_STATE_READY;
  CHECK(AppleAgxScanoutStoreColorMatrix(&client, m) == AppleAgxScanoutOk);
  CHECK(memcmp(Fake.Matrix, m, sizeof(m)) == 0 && !client.PresentPending);
  CHECK(AppleAgxScanoutReadColorStatus(&client, &status, &ret) ==
            AppleAgxScanoutOk &&
        status == APPLE_AGX_SCANOUT_COLOR_REFUSED && ret == 5u);
  CHECK(Fake.Violations == 0u);
}

int main(void) {
  TestMapping();
  TestCoalescing();
  TestClientWithoutCapability();
  TestClientStoredAndPending();
  TestClientStoredWhileDark();
  TestClientSwapEndsDuringTheCommand();
  TestColorMatrix();
  TestAbiValues();
  if (Failures != 0u) {
    fprintf(stderr, "apple_agx_brightness_test: %u failure(s)\n", Failures);
    return 1;
  }
  puts("apple_agx_brightness_test: OK");
  return 0;
}
