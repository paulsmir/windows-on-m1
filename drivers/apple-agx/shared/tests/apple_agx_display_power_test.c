#include "apple_agx_display_power.h"
#include "apple_agx_scanout.h"

#include <stdio.h>
#include <string.h>

/* Display power: the pure state machine and the broker client.  Catches: a
 * present allowed while the panel is (being) blanked; a blank issued twice or
 * never re-offered after BUSY; a refused blank stopping presents on a lit
 * panel; a refused ON leaving the picture waiting for another input; any
 * action without the capability; a display-power register touched on a broker
 * without it; a stored request mistaken for a pending swap (or the reverse),
 * also when the broker lit the panel between the reads and the command; a
 * lost lease taken for a renewed one. */

static unsigned int Failures;

#define CHECK(Condition)                                                      \
  do {                                                                        \
    if (!(Condition)) {                                                       \
      fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__,       \
              #Condition);                                                    \
      ++Failures;                                                             \
    }                                                                         \
  } while (0)

#define ON AppleAgxDisplayPowerOn
#define BLANKING AppleAgxDisplayPowerBlanking
#define BLANK AppleAgxDisplayPowerBlank
#define UNBLANKING AppleAgxDisplayPowerUnblanking
#define A_NONE AppleAgxDisplayPowerActionNone
#define A_BLANK AppleAgxDisplayPowerActionBlank
#define A_ON AppleAgxDisplayPowerActionOn

/* ---- state machine ---- */

static void TestUnsupportedNeverActs(void) {
  APPLE_AGX_DISPLAY_POWER p;

  AppleAgxDisplayPowerInit(&p, APPLE_AGX_DISPLAY_POWER_FALSE);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_NONE);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 0u) == A_NONE);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 1u) == A_NONE);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_NONE);
  CHECK(p.State == ON && AppleAgxDisplayPowerPresentsShown(&p));
  CHECK(p.Transitions == 0u && p.BlanksIssued == 0u && p.OnsIssued == 0u);
  CHECK(p.MonitorOff == 0u && p.SourceVisible == 1u);
  CHECK(AppleAgxDisplayPowerPresentsShown((void *)0));
  CHECK(AppleAgxDisplayPowerSetMonitor((void *)0, 1u) == A_NONE);
}

static void TestOffOnWithLatch(void) {
  APPLE_AGX_DISPLAY_POWER p;

  AppleAgxDisplayPowerInit(&p, APPLE_AGX_DISPLAY_POWER_TRUE);
  /* Visibility alone never blanks. */
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 0u) == A_NONE && p.State == ON);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_NONE && p.State == ON);
  /* Child D3: one BLANK, presents stop at once. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_BLANK);
  CHECK(p.State == BLANKING && !AppleAgxDisplayPowerPresentsShown(&p));
  /* Idempotent while the swap is outstanding. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_NONE);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerSwapPending);
  CHECK(p.State == BLANKING);
  /* D0 before the latch: nothing yet (one broker request at a time). */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_NONE && p.State == BLANKING);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerLatched);
  CHECK(p.State == BLANK && !AppleAgxDisplayPowerPresentsShown(&p));
  /* The owed ON is offered by the next input. */
  CHECK(AppleAgxDisplayPowerNextAction(&p) == A_ON && p.State == UNBLANKING);
  CHECK(!AppleAgxDisplayPowerPresentsShown(&p));
  AppleAgxDisplayPowerComplete(&p, A_ON, AppleAgxDisplayPowerStored);
  CHECK(p.State == ON && AppleAgxDisplayPowerPresentsShown(&p));
  CHECK(p.BlanksIssued == 1u && p.OnsIssued == 1u && p.Unexpected == 0u);
  CHECK(p.Transitions == 4u && p.LastFrom == UNBLANKING && p.LastTo == ON);
}

static void TestStoredBlankAndVisibilityReoffer(void) {
  APPLE_AGX_DISPLAY_POWER p;

  AppleAgxDisplayPowerInit(&p, APPLE_AGX_DISPLAY_POWER_TRUE);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 0u) == A_NONE);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_BLANK);
  /* Panel already dark at the broker: stored at once. */
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerStored);
  CHECK(p.State == BLANK);
  /* A source hidden while blank owes nothing; made visible it owes the light
   * without any D0, and a late D0 owes nothing more. */
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 0u) == A_NONE && p.State == BLANK);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_NONE);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 1u) == A_ON && p.MonitorOff == 0u);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_NONE);
  AppleAgxDisplayPowerComplete(&p, A_ON, AppleAgxDisplayPowerStored);
  CHECK(p.State == ON);
}

static void TestNoPathStaysDark(void) {
  APPLE_AGX_DISPLAY_POWER p;

  AppleAgxDisplayPowerInit(&p, APPLE_AGX_DISPLAY_POWER_TRUE);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_BLANK);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerStored);
  AppleAgxDisplayPowerSetPath(&p, 0u);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 1u) == A_NONE);
  CHECK(p.State == BLANK && p.MonitorOff == 1u);
  /* D0 is remembered and honoured once there is a path. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_NONE && p.State == BLANK);
  AppleAgxDisplayPowerSetPath(&p, 1u);
  CHECK(AppleAgxDisplayPowerNextAction(&p) == A_ON);
}

static void TestRefusals(void) {
  APPLE_AGX_DISPLAY_POWER p;

  AppleAgxDisplayPowerInit(&p, APPLE_AGX_DISPLAY_POWER_TRUE);
  /* BLANK busy: the panel stays lit and presents continue; re-offered. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_BLANK);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerBusy);
  CHECK(p.State == ON && AppleAgxDisplayPowerPresentsShown(&p) && p.Busy == 1u);
  CHECK(AppleAgxDisplayPowerSetVisible(&p, 0u) == A_BLANK);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerFailed);
  CHECK(p.State == ON && p.Failures == 1u);
  CHECK(AppleAgxDisplayPowerNextAction(&p) == A_BLANK);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerStored);
  CHECK(p.State == BLANK);
  /* ON refused: forced, so the picture never waits for another input. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_ON);
  AppleAgxDisplayPowerComplete(&p, A_ON, AppleAgxDisplayPowerFailed);
  CHECK(p.State == ON && AppleAgxDisplayPowerPresentsShown(&p));
  CHECK(p.ForcedOns == 1u && p.Unexpected == 0u);
  /* ON never swaps: a swap outcome is a protocol violation, still lit. */
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 1u) == A_BLANK);
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerStored);
  CHECK(AppleAgxDisplayPowerSetMonitor(&p, 0u) == A_ON);
  AppleAgxDisplayPowerComplete(&p, A_ON, AppleAgxDisplayPowerSwapPending);
  CHECK(p.State == ON && p.ForcedOns == 2u && p.Unexpected == 1u);
  /* A completion that belongs to no request changes nothing. */
  AppleAgxDisplayPowerComplete(&p, A_BLANK, AppleAgxDisplayPowerLatched);
  AppleAgxDisplayPowerComplete(&p, A_ON, AppleAgxDisplayPowerStored);
  CHECK(p.State == ON && p.Unexpected == 3u);
}

/* ---- fake broker page (state machine of m1n1 power/display-power-lease) ---- */

#define TRACE_MAX 64u
typedef struct _FAKE {
  APPLE_AGX_SCANOUT_U32 Caps;
  APPLE_AGX_SCANOUT_U32 State;
  APPLE_AGX_SCANOUT_U32 Result;
  APPLE_AGX_SCANOUT_U32 Power;
  APPLE_AGX_SCANOUT_U32 Dark;
  APPLE_AGX_SCANOUT_U32 Staged;
  APPLE_AGX_SCANOUT_U32 IrqStatus;
  APPLE_AGX_SCANOUT_U32 Unlatched;
  APPLE_AGX_SCANOUT_U64 Receipt;
  APPLE_AGX_SCANOUT_U64 Latched;
  APPLE_AGX_SCANOUT_U64 RequestSequence;
  APPLE_AGX_SCANOUT_U32 Commands;
  APPLE_AGX_SCANOUT_U32 BlankSwaps;
  APPLE_AGX_SCANOUT_U32 Relit; /* lights between the reads and COMMAND */
  APPLE_AGX_SCANOUT_U32 Violations; /* access without the bit */
  APPLE_AGX_SCANOUT_U32 Trace[TRACE_MAX];
  APPLE_AGX_SCANOUT_U32 TraceCount;
} FAKE;

static FAKE Fake;

static void Note(APPLE_AGX_SCANOUT_U32 Reg, APPLE_AGX_SCANOUT_U32 Write) {
  if (Fake.TraceCount < TRACE_MAX)
    Fake.Trace[Fake.TraceCount++] = Reg | (Write << 16u);
}

static APPLE_AGX_SCANOUT_BOOL Allowed(APPLE_AGX_SCANOUT_U32 Reg) {
  if (Reg >= APPLE_AGX_SCANOUT_V3_MMIO_SIZE &&
      (Fake.Caps & APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER) == 0u) {
    ++Fake.Violations;
    return APPLE_AGX_SCANOUT_FALSE;
  }
  if (Reg >= APPLE_AGX_SCANOUT_DISPLAY_POWER_MMIO_SIZE) {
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
  if (!Allowed(reg))
    return APPLE_AGX_SCANOUT_FALSE;
  Note(reg, 0u);
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_MAGIC: *Value = APPLE_AGX_SCANOUT_MAGIC; break;
  case APPLE_AGX_SCANOUT_REG_ABI_VERSION:
    *Value = APPLE_AGX_SCANOUT_ABI_VERSION_V2; break;
  case APPLE_AGX_SCANOUT_REG_CAPABILITIES: *Value = Fake.Caps; break;
  case APPLE_AGX_SCANOUT_REG_STATE: *Value = Fake.State; break;
  case APPLE_AGX_SCANOUT_REG_RESULT: *Value = Fake.Result; break;
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS: *Value = Fake.IrqStatus; break;
  case APPLE_AGX_SCANOUT_REG_DISPLAY_POWER: *Value = Fake.Power; break;
  case APPLE_AGX_SCANOUT_REG_PANEL_DARK: *Value = Fake.Dark; break;
  default: return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL FakeRead64(void *Context,
                                         APPLE_AGX_SCANOUT_U32 Offset,
                                         APPLE_AGX_SCANOUT_U64 *Value) {
  APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  Note(reg, 0u);
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_RECEIPT_SEQUENCE: *Value = Fake.Receipt; break;
  case APPLE_AGX_SCANOUT_REG_LATCHED_SEQUENCE: *Value = Fake.Latched; break;
  default: return APPLE_AGX_SCANOUT_FALSE;
  }
  return APPLE_AGX_SCANOUT_TRUE;
}

static void FakeAccept(void) {
  Fake.Result = APPLE_AGX_SCANOUT_BROKER_OK;
  Fake.Receipt = Fake.RequestSequence;
}

static void FakeDisplayPower(void) {
  if (Fake.Relit != 0u) {
    Fake.Power = APPLE_AGX_SCANOUT_DISPLAY_ON;
    Fake.Dark = 0u;
  }
  if (Fake.Staged == APPLE_AGX_SCANOUT_DISPLAY_RENEW) {
    FakeAccept();
    if (Fake.Power != APPLE_AGX_SCANOUT_DISPLAY_BLANK)
      Fake.Result = APPLE_AGX_SCANOUT_BROKER_DISPLAY_LEASE_LOST;
    return;
  }
  if (Fake.Staged > APPLE_AGX_SCANOUT_DISPLAY_BLANK) {
    Fake.Result = APPLE_AGX_SCANOUT_BROKER_INVALID_COMMAND;
    Fake.Receipt = Fake.RequestSequence;
    return;
  }
  if (Fake.State != APPLE_AGX_SCANOUT_STATE_READY &&
      Fake.State != APPLE_AGX_SCANOUT_STATE_ACTIVE) {
    Fake.Result = Fake.State == APPLE_AGX_SCANOUT_STATE_UNREGISTERED
                      ? APPLE_AGX_SCANOUT_BROKER_INVALID_POOL
                      : APPLE_AGX_SCANOUT_BROKER_BUSY;
    if (Fake.State == APPLE_AGX_SCANOUT_STATE_UNREGISTERED)
      Fake.Receipt = Fake.RequestSequence;
    return;
  }
  if (Fake.Staged == Fake.Power || Fake.Staged == APPLE_AGX_SCANOUT_DISPLAY_ON ||
      Fake.Dark != 0u) {
    Fake.Power = Fake.Staged;
    FakeAccept();
    return;
  }
  if (Fake.Unlatched) {
    Fake.Result = APPLE_AGX_SCANOUT_BROKER_BUSY;
    return;
  }
  Fake.Result = APPLE_AGX_SCANOUT_BROKER_OK;
  Fake.State = APPLE_AGX_SCANOUT_STATE_PENDING;
  ++Fake.BlankSwaps;
}

static APPLE_AGX_SCANOUT_BOOL FakeWrite32(void *Context,
                                          APPLE_AGX_SCANOUT_U32 Offset,
                                          APPLE_AGX_SCANOUT_U32 Value) {
  APPLE_AGX_SCANOUT_U32 reg = Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET;
  (void)Context;
  if (!Allowed(reg))
    return APPLE_AGX_SCANOUT_FALSE;
  Note(reg, 1u);
  switch (reg) {
  case APPLE_AGX_SCANOUT_REG_IRQ_STATUS:
    Fake.IrqStatus &= ~(Value & APPLE_AGX_SCANOUT_IRQ_MASK);
    break;
  case APPLE_AGX_SCANOUT_REG_DISPLAY_POWER: Fake.Staged = Value; break;
  case APPLE_AGX_SCANOUT_REG_COMMAND:
    ++Fake.Commands;
    if (Value == APPLE_AGX_SCANOUT_CMD_DISPLAY_POWER &&
        (Fake.Caps & APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER) != 0u)
      FakeDisplayPower();
    else {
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
  (void)Context;
  if (Offset - APPLE_AGX_SCANOUT_MMIO_OFFSET !=
      APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE)
    return APPLE_AGX_SCANOUT_FALSE;
  Note(APPLE_AGX_SCANOUT_REG_REQUEST_SEQUENCE, 1u);
  Fake.RequestSequence = Value;
  return APPLE_AGX_SCANOUT_TRUE;
}

static APPLE_AGX_SCANOUT_BOOL FakePause(void *Context) {
  (void)Context;
  return APPLE_AGX_SCANOUT_TRUE;
}

/* The service applied and DCP latched the pending swap (a blank one when
 * DISPLAY_POWER queued it). */
static void FakeLatch(APPLE_AGX_SCANOUT_BOOL Blank) {
  Fake.State = APPLE_AGX_SCANOUT_STATE_ACTIVE;
  Fake.Receipt = Fake.RequestSequence;
  Fake.Latched = Fake.RequestSequence;
  Fake.IrqStatus |= APPLE_AGX_SCANOUT_IRQ_LATCHED;
  if (Blank) {
    Fake.Power = APPLE_AGX_SCANOUT_DISPLAY_BLANK;
    Fake.Dark = 1u;
  }
}

static void Boot(APPLE_AGX_SCANOUT_CLIENT *Client, APPLE_AGX_SCANOUT_U32 Caps,
                 APPLE_AGX_SCANOUT_U32 State) {
  APPLE_AGX_SCANOUT_IO io;
  memset(&Fake, 0, sizeof(Fake));
  Fake.Caps = Caps;
  Fake.State = State;
  memset(&io, 0, sizeof(io));
  io.NowMs = FakeNow;
  io.Read32 = FakeRead32;
  io.Read64 = FakeRead64;
  io.Write32 = FakeWrite32;
  io.Write64 = FakeWrite64;
  io.Pause = FakePause;
  CHECK(AppleAgxScanoutInitialize(Client, &io, 1ULL, 4u) == AppleAgxScanoutOk);
  CHECK(AppleAgxScanoutQualify(Client) == AppleAgxScanoutOk);
  Fake.TraceCount = 0u;
}

#define V2_CAPS APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES
#define DP_CAPS (V2_CAPS | APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER)

static void TestClientWithoutCapability(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_U64 sequence = 7ULL;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_TRUE;

  Boot(&client, V2_CAPS | APPLE_AGX_SCANOUT_CAP_TWO_LAYERS,
       APPLE_AGX_SCANOUT_STATE_ACTIVE);
  CHECK(!AppleAgxScanoutDisplayPowerAdvertised(&client));
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutMissingCapabilities);
  CHECK(sequence == 0ULL && !pending);
  CHECK(Fake.Violations == 0u && Fake.Commands == 0u && Fake.TraceCount == 0u);
  /* V1 broker with the bit: not advertised to this client. */
  Boot(&client, APPLE_AGX_SCANOUT_REQUIRED_CAPABILITIES |
                    APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER,
       APPLE_AGX_SCANOUT_STATE_READY);
  CHECK(!AppleAgxScanoutDisplayPowerAdvertised(&client));
}

static void TestClientBlankAndOn(void) {
  APPLE_AGX_SCANOUT_CLIENT client;
  APPLE_AGX_SCANOUT_U64 sequence = 0ULL;
  APPLE_AGX_SCANOUT_U64 latched = 0ULL;
  APPLE_AGX_SCANOUT_U32 irq = 0u;
  APPLE_AGX_SCANOUT_U32 commands;
  APPLE_AGX_SCANOUT_BOOL pending = APPLE_AGX_SCANOUT_FALSE;

  Boot(&client, DP_CAPS, APPLE_AGX_SCANOUT_STATE_ACTIVE);
  CHECK(AppleAgxScanoutDisplayPowerAdvertised(&client));
  /* Bad argument: refused without MMIO. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client, 3u, &sequence, &pending) ==
        AppleAgxScanoutInvalidArgument);
  CHECK(Fake.TraceCount == 0u);
  /* BLANK on a lit ACTIVE panel: one swap pending until its latch. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(pending && client.PresentPending &&
        client.PendingPresentSequence == sequence && Fake.BlankSwaps == 1u);
  /* Anything else while it is outstanding: Busy, no command. */
  commands = Fake.Commands;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_ON,
                                         &sequence, &pending) ==
        AppleAgxScanoutBusy);
  CHECK(Fake.Commands == commands);
  FakeLatch(APPLE_AGX_SCANOUT_TRUE);
  CHECK(AppleAgxScanoutConsumeInterrupt(&client, &irq, &latched) ==
        AppleAgxScanoutOk);
  CHECK(!client.PresentPending && latched == Fake.Latched);
  /* BLANK again on the dark panel: stored at once. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(!pending && !client.PresentPending && Fake.BlankSwaps == 1u);
  /* RENEW while blank: stored, no swap, still blank. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_RENEW,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(!pending && !client.PresentPending &&
        Fake.Power == APPLE_AGX_SCANOUT_DISPLAY_BLANK);
  /* ON: stored at once; the panel stays dark until a present. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_ON,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(!pending && Fake.Power == APPLE_AGX_SCANOUT_DISPLAY_ON);
  /* BLANK on the still-dark panel after ON: stored, no swap. */
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(!pending && Fake.BlankSwaps == 1u);
  /* The broker lit the panel: RENEW reports the lost lease. */
  Fake.Power = APPLE_AGX_SCANOUT_DISPLAY_ON;
  Fake.Dark = 0u;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_RENEW,
                                         &sequence, &pending) ==
        AppleAgxScanoutBrokerRejected);
  CHECK(!pending && !client.PresentPending &&
        client.LastBrokerResult == APPLE_AGX_SCANOUT_BROKER_DISPLAY_LEASE_LOST);
  /* It lit a dark panel after the client's reads: the BLANK is a swap. */
  Fake.Power = APPLE_AGX_SCANOUT_DISPLAY_ON;
  Fake.Dark = 1u;
  Fake.Relit = 1u;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutOk);
  CHECK(pending && client.PresentPending && Fake.BlankSwaps == 2u);
  Fake.Relit = 0u;
  FakeLatch(APPLE_AGX_SCANOUT_TRUE);
  CHECK(AppleAgxScanoutConsumeInterrupt(&client, &irq, &latched) ==
        AppleAgxScanoutOk);
  /* Broker BUSY (an earlier swap not latched): Busy, not a refusal. */
  Fake.Dark = 0u;
  Fake.Power = APPLE_AGX_SCANOUT_DISPLAY_ON;
  Fake.Unlatched = 1u;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutBusy);
  CHECK(!pending && !client.PresentPending);
  Fake.Unlatched = 0u;
  /* PENDING / UNREGISTERED / FAILED read first: no command. */
  commands = Fake.Commands;
  Fake.State = APPLE_AGX_SCANOUT_STATE_PENDING;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_BLANK,
                                         &sequence, &pending) ==
        AppleAgxScanoutBusy);
  Fake.State = APPLE_AGX_SCANOUT_STATE_UNREGISTERED;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_ON,
                                         &sequence, &pending) ==
        AppleAgxScanoutNotQualified);
  Fake.State = APPLE_AGX_SCANOUT_STATE_FAILED;
  CHECK(AppleAgxScanoutQueueDisplayPower(&client,
                                         APPLE_AGX_SCANOUT_DISPLAY_ON,
                                         &sequence, &pending) ==
        AppleAgxScanoutNotQualified);
  CHECK(Fake.Commands == commands);
  CHECK(Fake.Violations == 0u);
}

static void TestAbiValues(void) {
  CHECK(APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER == 0x800u);
  CHECK((APPLE_AGX_SCANOUT_CAP_DISPLAY_POWER &
         (APPLE_AGX_SCANOUT_V2_PRESENT_CAPABILITIES |
          APPLE_AGX_SCANOUT_CAP_RGBA8888 | APPLE_AGX_SCANOUT_CAP_SCALED_SOURCE |
          APPLE_AGX_SCANOUT_CAP_TWO_LAYERS)) == 0u);
  CHECK(APPLE_AGX_SCANOUT_REG_DISPLAY_POWER == 0x150u);
  CHECK(APPLE_AGX_SCANOUT_REG_PANEL_DARK ==
        APPLE_AGX_SCANOUT_REG_DISPLAY_POWER + 4u);
  CHECK(APPLE_AGX_SCANOUT_CMD_DISPLAY_POWER == 6u);
  CHECK(APPLE_AGX_SCANOUT_BROKER_DISPLAY_BLANK == 25u);
  CHECK(APPLE_AGX_SCANOUT_BROKER_DISPLAY_LEASE_LOST == 26u);
  CHECK(APPLE_AGX_SCANOUT_BLANK_LEASE_MS == 20000u);
  /* The window ends before the retained-root window (AGX_RR_OFFSET 0x600). */
  CHECK(APPLE_AGX_SCANOUT_MMIO_OFFSET +
            APPLE_AGX_SCANOUT_DISPLAY_POWER_MMIO_SIZE <= 0x600u);
}

int main(void) {
  TestUnsupportedNeverActs();
  TestOffOnWithLatch();
  TestStoredBlankAndVisibilityReoffer();
  TestNoPathStaysDark();
  TestRefusals();
  TestClientWithoutCapability();
  TestClientBlankAndOn();
  TestAbiValues();
  if (Failures != 0u) {
    fprintf(stderr, "apple_agx_display_power_test: %u failure(s)\n", Failures);
    return 1;
  }
  puts("apple_agx_display_power_test: OK");
  return 0;
}
