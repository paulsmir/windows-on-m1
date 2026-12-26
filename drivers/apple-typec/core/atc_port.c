/* SPDX-License-Identifier: MIT */
#include "atc_port.h"

#include <string.h>

#define MS 1000ull
#define DEBOUNCE (500 * MS)      /* a new cable must stay that long */
#define RELEASE_LIMIT (200 * MS) /* for the display driver */
#define ROLE_LIMIT (5000 * MS)   /* until a reported host exists */
#define ROLE_SETTLE (10000 * MS) /* it may still appear and read registers */
#define HALT_POLL (10 * MS)
/* Then the controller is stopped by us.  Asleep, the host sleeps already.
 * Awake, its driver may still be about to go: the order is not documented. */
#define HALT_LIMIT(port) ((port)->Asleep ? 1000 * MS : 60000 * MS)
#define HALT_SETTLE (100 * MS) /* late reads of the removed USB driver */
#define RETRY_SETUP (100 * MS)
#define MAX_FAILURES 2u
#define STEPS_PER_RUN 32u

/* ---- policy -------------------------------------------------------------- */

uint32_t AtcPortLanes(AXD_PHY_MODE mode) {
  return mode == AxdPhyDp4 ? 4u : mode == AxdPhyUsb3Dp2 ? 2u : 0u;
}

static bool SuperSpeed(AXD_PHY_MODE mode) {
  return mode == AxdPhyUsb3 || mode == AxdPhyUsb3Dp2;
}

AXD_PHY_MODE AtcPortMode(const AXD_HPM_PORT_STATUS *status,
                         bool displayAllowed) {
  AXD_PHY_MODE mode;
  uint32_t lanes;

  /* A charger, or a computer that wants to be the host: this port has no
   * device function. */
  if (!status->PlugPresent || !status->WeAreHost)
    return AxdPhyOff;
  if (status->Dp && displayAllowed && !status->Thunderbolt && !status->Usb4 &&
      AxdPinAssignment(status->PinLetter, &mode, &lanes))
    return mode;
  return status->Usb3 ? AxdPhyUsb3 : AxdPhyUsb2;
}

/* ---- helpers ------------------------------------------------------------- */

static bool Same(const ATC_SETTING *a, const ATC_SETTING *b) {
  if (a->Mode == AxdPhyOff || b->Mode == AxdPhyOff)
    return a->Mode == b->Mode;
  return a->Mode == b->Mode && a->Flipped == b->Flipped && a->Plug == b->Plug;
}

static void Earlier(ATC_PORT *port, uint64_t time) {
  if (time != 0 && (port->Next == 0 || time < port->Next))
    port->Next = time;
}

/* Always false: no step was taken.  time 0: only an event helps. */
static bool Wait(ATC_PORT *port, ATC_WAIT reason, uint64_t time) {
  port->Wait = reason;
  Earlier(port, time);
  return false;
}

static void Tell(ATC_PORT *port, ATC_EVENT_KIND kind, uint32_t value) {
  ATC_EVENT event;

  if (!port->Listener)
    return;
  memset(&event, 0, sizeof(event));
  event.Kind = kind;
  event.Epoch = port->Epoch;
  event.Value = value;
  event.Deadline = kind == AtcEventGoing ? port->GoingUntil : 0;
  port->Ops->Event(port->Context, &event);
}

/* ---- the controller ------------------------------------------------------ */

static void ReadController(ATC_PORT *port, uint64_t now) {
  static const uint64_t pause[] = {10 * MS, 100 * MS, 1000 * MS};
  ATC_CONTROLLER controller;
  AXD_HPM_PORT_STATUS status;
  ATC_SETTING seen;
  bool ok;

  if (!port->ControllerEvent &&
      (port->ReadAgain == 0 || now < port->ReadAgain))
    return;
  /* While a retry is planned a new interrupt does not make it earlier. */
  if (port->ReadFailed && now < port->ReadAgain)
    return;
  port->ControllerEvent = false; /* before the read: a later one counts */
  memset(&controller, 0, sizeof(controller));
  ok = port->Ops->ReadController(port->Context, &controller);
  port->PlugEvent = port->PlugEvent || controller.PlugEvent;
  port->DataEvent = port->DataEvent || controller.DataEvent;
  if (!ok) {
    /* Never "nothing attached" because of a failed read. */
    port->ReadFailed = true;
    port->ReadAgain = now + pause[port->ReadFailures];
    if (port->ReadFailures < sizeof(pause) / sizeof(pause[0]) - 1u)
      port->ReadFailures++;
    return;
  }
  port->ReadFailed = false;
  port->ReadFailures = 0;
  port->ReadAgain =
      port->Config.PollPeriod != 0 ? now + port->Config.PollPeriod : 0;

  AxdHpmDecodeStatus(port->Config.Controller, controller.Status,
                     controller.DataStatus, &status);
  seen.Mode = AtcPortMode(&status, port->Config.DisplayAllowed);
  seen.Flipped = status.Flipped;
  seen.Plug = port->Seen.Plug;
  /* Out and in again between two reads. */
  if (port->PlugEvent || port->Seen.Mode == AxdPhyOff)
    seen.Plug++;
  if (!Same(&seen, &port->Seen)) {
    port->SeenAt = now;
    port->Failures = 0;
    port->TryAgain = 0;
  }
  port->Seen = seen;
  /* The status was written and is the same: the level was low in between. */
  if (port->Hpd && status.HpdLevel && port->DataEvent && !status.HpdIrq &&
      controller.DataStatus == port->DataStatus)
    port->HpdLost = true;
  port->DataStatus = controller.DataStatus;
  port->Hpd = status.HpdLevel && AtcPortLanes(seen.Mode) != 0;
  if (port->Hpd && status.HpdIrq && port->DataEvent)
    port->HpdPulse = true;
  port->PlugEvent = port->DataEvent = false;
}

static ATC_SETTING Wanted(ATC_PORT *port, uint64_t now) {
  static const ATC_SETTING off = {AxdPhyOff, false, 0};

  if (port->Asleep)
    return off;
  if (port->Restore)
    return port->Before;
  if (port->Seen.Mode == AxdPhyOff || Same(&port->Seen, &port->Now))
    return port->Seen;
  if (now >= port->SeenAt + DEBOUNCE)
    return port->Seen;
  Earlier(port, port->SeenAt + DEBOUNCE);
  /* Another mode for the same cable: the old one stays until then. */
  return port->Seen.Plug == port->Now.Plug ? port->Now : off;
}

/* ---- down ---------------------------------------------------------------- */

static bool DisplayDown(ATC_PORT *port, uint64_t now) {
  if (!port->Going) {
    port->Going = true;
    port->GoingUntil = now + RELEASE_LIMIT;
    Tell(port, AtcEventGoing, 0);
    return true;
  }
  if (port->Claimed && now < port->GoingUntil)
    return Wait(port, AtcWaitDisplay, port->GoingUntil);
  if (port->Claimed)
    port->Ops->Unroute(port->Context);
  port->Claimed = false;
  port->Offered = false;
  port->Going = false;
  return true;
}

static bool Dismiss(ATC_PORT *port) {
  port->Reported = false;
  port->Dismissed = port->HostRole;
  port->Ops->Report(port->Context, false);
  return true;
}

static bool UsbDown(ATC_PORT *port, uint64_t now) {
  bool host = port->HostRole;

  if (!port->Asleep) {
    if (port->Reported) {
      /* Two reports in a row are not documented: first the answer. */
      if (!host && now < port->ReportedAt + ROLE_LIMIT)
        return Wait(port, AtcWaitHost, port->ReportedAt + ROLE_LIMIT);
      port->SettleUntil = host ? 0 : now + ROLE_SETTLE;
      return Dismiss(port);
    }
    /* A program may hold a USB disk.  Changing the PHY under a running
     * controller can hang the machine, so there is no time limit. */
    if (host)
      return Wait(port, AtcWaitRemoval, 0);
    if (now < port->SettleUntil)
      return Wait(port, AtcWaitSettle, port->SettleUntil);
  }
  if (!port->Ops->XhciHalted(port->Context)) {
    port->HaltedSince = 0;
    if (port->RunningSince == 0)
      port->RunningSince = now;
    if (now >= port->RunningSince + HALT_LIMIT(port)) {
      port->Ops->XhciStop(port->Context);
      port->RunningSince = now;
    }
    return Wait(port, AtcWaitHalt, now + HALT_POLL);
  }
  port->RunningSince = 0;
  if (port->HaltedSince == 0)
    port->HaltedSince = now;
  if (!port->Asleep && now < port->HaltedSince + HALT_SETTLE)
    return Wait(port, AtcWaitSettle, port->HaltedSince + HALT_SETTLE);
  port->HaltedSince = 0;
  port->Ops->UsbDown(port->Context);
  port->UsbUp = false;
  return true;
}

static bool Down(ATC_PORT *port, uint64_t now) {
  if (port->Offered)
    return DisplayDown(port, now);
  if (port->UsbUp)
    return UsbDown(port, now);
  /* A PHY that does not confirm "off" is set up from the beginning anyway. */
  (void)port->Ops->PhySet(port->Context, AxdPhyOff, false);
  port->Now.Mode = AxdPhyOff;
  return true;
}

/* ---- up ------------------------------------------------------------------ */

static bool SetupFailed(ATC_PORT *port, uint64_t now) {
  (void)port->Ops->PhySet(port->Context, AxdPhyOff, false);
  port->Now.Mode = AxdPhyOff;
  port->Failures++;
  port->TryAgain = now + RETRY_SETUP;
  if (port->Failures >= MAX_FAILURES)
    port->Restore = false; /* the USB host will be removed */
  return true;
}

static bool Up(ATC_PORT *port, const ATC_SETTING *wanted, uint64_t now) {
  if (port->Failures >= MAX_FAILURES)
    return Wait(port, AtcWaitResting, 0);
  if (now < port->TryAgain)
    return Wait(port, AtcWaitSettle, port->TryAgain);
  /* Except after a sleep: then the host cannot go without its controller. */
  if (port->HostRole && !port->Reported && !port->Restore)
    return Wait(port, AtcWaitRemoval, 0);
  if (!port->Ops->PhySet(port->Context, wanted->Mode, wanted->Flipped))
    return SetupFailed(port, now);
  port->Now = *wanted;
  /* The controller works before the operating system hears of it. */
  if (!port->Ops->DartReady(port->Context) ||
      !port->Ops->UsbUp(port->Context, SuperSpeed(wanted->Mode))) {
    port->Ops->UsbDown(port->Context);
    return SetupFailed(port, now);
  }
  port->UsbUp = true;
  port->Failures = 0;
  port->Restore = false;
  return true;
}

/* The setting is right.  Who has to know? */
static bool Announce(ATC_PORT *port, uint64_t now) {
  if (port->Now.Mode == AxdPhyOff)
    return false;
  if (!port->Reported) {
    if (port->HostRole)
      return Wait(port, AtcWaitRemoval, 0);
    port->Reported = true; /* before the call: it may answer at once */
    port->ReportedAt = now;
    port->Ops->Report(port->Context, true);
    return true;
  }
  if (AtcPortLanes(port->Now.Mode) == 0)
    return false;
  if (!port->Offered) {
    port->Offered = true;
    port->Epoch++;
    port->Told = false;
    return true;
  }
  if (port->Listener && !port->Told) {
    port->Told = true;
    port->HpdTold = false;
    port->HpdPulse = port->HpdLost = false;
    Tell(port, AtcEventAvailable, AtcPortLanes(port->Now.Mode));
    return true;
  }
  if (port->Told && (port->HpdTold != port->Hpd || port->HpdLost)) {
    port->HpdTold = !port->HpdTold; /* lost: low now, high in the next step */
    port->HpdPulse = port->HpdLost = false;
    Tell(port, AtcEventHpd, port->HpdTold);
    return true;
  }
  if (port->HpdPulse) {
    port->HpdPulse = false; /* set only while the level is high */
    Tell(port, AtcEventHpdPulse, 0);
    return true;
  }
  return false;
}

/* ---- run ----------------------------------------------------------------- */

static bool Step(ATC_PORT *port) {
  uint64_t now = port->Ops->Now(port->Context);
  ATC_SETTING wanted;

  ReadController(port, now);
  if (port->ReadAgain != 0)
    Earlier(port, port->ReadAgain > now ? port->ReadAgain : now + 1u);
  wanted = Wanted(port, now);

  /* A USB host must go if it has no controller, or if it appeared only after
   * it was told to go. */
  if (!port->HostRole)
    port->Dismissed = false;
  if (!port->Asleep && !port->Restore &&
      (port->Reported ? !port->UsbUp : port->HostRole && !port->Dismissed))
    return Dismiss(port);

  /* A display that is being taken away does not come back in this epoch. */
  if (port->Going || !Same(&wanted, &port->Now))
    return port->Going || port->Now.Mode != AxdPhyOff
               ? Down(port, now)
               : Up(port, &wanted, now);
  return Announce(port, now);
}

void AtcPortInit(ATC_PORT *port, const ATC_PORT_CONFIG *config,
                 const ATC_PORT_OPS *ops, void *context) {
  memset(port, 0, sizeof(*port));
  port->Config = *config;
  port->Ops = ops;
  port->Context = context;
  port->ControllerEvent = true; /* read the state of a cable already there */
}

void AtcPortPoll(ATC_PORT *port, uint64_t period) {
  if (port->Config.PollPeriod == period)
    return;
  port->Config.PollPeriod = period;
  if (!port->ReadFailed) /* else the retry comes first */
    port->ReadAgain =
        period != 0 ? port->Ops->Now(port->Context) + period : 0;
}

uint64_t AtcPortRun(ATC_PORT *port) {
  uint32_t i;

  for (i = 0; i < STEPS_PER_RUN; i++) {
    port->Next = 0;
    port->Wait = AtcWaitNothing;
    if (!Step(port))
      return port->Next;
  }
  return port->Ops->Now(port->Context) + 1u;
}

void AtcPortSleep(ATC_PORT *port) {
  if (port->Asleep)
    return;
  /* Interrupted while waking up: the older setting still counts. */
  if (!port->Restore)
    port->Before = port->Now;
  port->Restore = false;
  port->Asleep = true;
}

bool AtcPortIsOff(const ATC_PORT *port) {
  return port->Now.Mode == AxdPhyOff && !port->UsbUp;
}

void AtcPortWake(ATC_PORT *port) {
  if (!port->Asleep)
    return;
  port->Asleep = false;
  if (port->Offered) { /* it did not get that far */
    port->GoingUntil = port->Ops->Now(port->Context);
    if (!port->Going)
      Tell(port, AtcEventGoing, 0);
    port->Offered = port->Going = port->Claimed = false;
  }
  port->UsbUp = false;
  port->Now.Mode = AxdPhyOff;
  port->Failures = 0;
  port->TryAgain = 0;
  port->RunningSince = 0;
  port->HaltedSince = 0;
  /* Only for a USB host, also one that is being removed: it may still read the
   * registers.  A display is offered anew. */
  port->Restore = (port->Reported || port->HostRole) &&
                  port->Before.Mode != AxdPhyOff;
  port->ControllerEvent = true;
  port->ReadFailed = false;
  port->ReadFailures = 0;
  port->ReadAgain = 0;
}

bool AtcPortIsRestored(const ATC_PORT *port) { return !port->Restore; }

/* ---- the display driver --------------------------------------------------- */

void AtcPortListen(ATC_PORT *port, bool listener) {
  if (port->Claimed)
    port->Ops->Unroute(port->Context);
  port->Claimed = false;
  port->Listener = listener;
  port->Told = false;
}

static bool DoLink(ATC_PORT *port, const AXD_PHY_OP *op) {
  switch (op->Kind) {
  case AxdPhyOpActivate:
  case AxdPhyOpDeactivate:
  case AxdPhyOpSetDrive: /* answered, not programmed: as Asahi does */
    return true;
  case AxdPhyOpSetLanes: /* the lanes follow the mode of the PHY */
    return op->Value <= AtcPortLanes(port->Now.Mode);
  case AxdPhyOpSetLinkRate:
    return op->Value == 0 || port->Ops->LinkRate(port->Context, op->Value);
  default:
    return false;
  }
}

void AtcPortRequest(ATC_PORT *port, const ATC_REQUEST *request) {
  bool current = port->Offered && port->Told && request->Epoch == port->Epoch;
  ATC_EVENT answer;
  bool ok = false;

  switch (request->Kind) {
  case AtcRequestAcquire:
    if (!current || port->Going)
      break;
    if (port->Claimed) {
      ok = port->Pipe == request->Value;
      break;
    }
    ok = port->Ops->Route(port->Context, request->Value);
    if (!ok)
      break;
    port->Claimed = true;
    port->Pipe = request->Value;
    break;
  case AtcRequestLink:
    ok = current && port->Claimed && !port->Going && DoLink(port, &request->Link);
    break;
  case AtcRequestRelease:
    ok = true; /* also when the port has gone on already */
    if (current && port->Claimed) {
      port->Ops->Unroute(port->Context);
      port->Claimed = false;
    }
    break;
  default:
    break;
  }
  memset(&answer, 0, sizeof(answer));
  answer.Kind = AtcEventAnswer;
  answer.Epoch = request->Epoch;
  answer.Id = request->Id;
  answer.Value = ok;
  if (port->Listener)
    port->Ops->Event(port->Context, &answer);
}
