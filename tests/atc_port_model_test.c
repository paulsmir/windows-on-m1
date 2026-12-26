/* SPDX-License-Identifier: MIT */
/*
 * The port core against a model of everything around it: cable, port
 * controller, PHY, USB controller, the operating system's USB host and the
 * display driver.  The model checks the rules of the hardware at every
 * operation.  The life of a port is then repeated with one fault at each step.
 */
#include "atc_port.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MS 1000ull

static const char *Where = "";
#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s  [%s, step %u]\n", __FILE__, __LINE__, #x,     \
              Where, Steps);                                                   \
      abort();                                                                 \
    }                                                                          \
  } while (0)

typedef enum FAULT {
  FaultNone = 0,
  FaultRead,      /* read n of the controller fails */
  FaultReadLong,  /* reads n to n + 5 fail */
  FaultReadHalf,  /* read n fails after it has cleared the events */
  FaultPhy,       /* PHY set-up n fails */
  FaultPhyTwice,  /* set-ups n and n + 1 */
  FaultUsb,       /* start n of the USB controller fails */
  FaultDart,      /* check n of the DART fails */
  FaultRoute,     /* route n fails */
  FaultRunning,   /* the controller does not halt at removal n */
  FaultSilent,    /* the display driver does not release at n */
  FaultHold,      /* a program holds the USB host for 30 s at removal n */
  FaultNoHost,    /* no host is created for report n */
  FaultLateHost,  /* the host for report n comes after 8 s */
  FaultVeryLateHost, /* ... after 40 s */
  FaultUnplug,    /* the cable goes at step n */
  FaultReplug,    /* the cable goes and comes at step n, seen as one event */
  FaultFlip,      /* the cable comes back the other way round at step n */
  FaultOther,     /* another device: other mode, at step n */
  FaultSleep,     /* the machine sleeps at step n */
  FaultShortSleep, /* ... and wakes again before the port is off */
  FaultCount,
} FAULT;

static struct {
  FAULT Kind;
  uint32_t At, Seen;
  bool Hit;
} F;

static uint64_t Clock;
static uint32_t Steps; /* operations of this life */

static bool Fires(FAULT kind) {
  if (F.Kind != kind || ++F.Seen != F.At)
    return false;
  F.Hit = true;
  return true;
}

/* ---- the world ------------------------------------------------------------ */

static ATC_PORT Port;

typedef enum HOST { HostNone = 0, HostComing, HostHere, HostLeaving } HOST;

static struct {
  /* Cable and controller. */
  uint32_t Status, Data;
  bool PlugEvent, DataEvent, Masked;
  uint32_t ReadsToFail, Reads;

  /* Hardware. */
  bool Power;
  AXD_PHY_MODE Mode;
  bool Flipped;
  uint32_t PhyToFail;
  uint64_t PhyFailedAt;
  bool Usb, Super, Dart; /* the USB controller is out of reset */
  bool Running;          /* xHCI runs */
  bool Stuck;            /* ... and does not halt by itself */
  bool Routed;
  uint32_t Rate;

  /* The operating system. */
  HOST Host;
  uint64_t HostAt;
  bool Want; /* the last report */
  uint64_t LastChildAccess;

  /* The display driver. */
  bool Listener;
  uint32_t Epoch, Lanes;
  bool Available, Hpd, Claimed, Going;
  uint64_t ReleaseAt;
  uint32_t Pulses, Answers, Asked, NextId;
  bool LastOk;

  /* Counters. */
  uint32_t Reports, Hosts, Offers, Levels;
} W;

#define PLUG 1u
#define FLIP 0x10u
#define HOSTROLE 0x40u
#define USB2 0x11u
#define USB3 0x31u
#define DP(pin) (0x100u | (pin) << 10)
#define PIN_E 0u
#define PIN_C 1u /* without the USB3 bit */
#define PIN_D 1u /* with it */
#define PULSE 0x4000u
#define LEVEL 0x8000u

static void Act(void); /* things that happen between two operations */

static void Interrupt(void) {
  if (!W.Masked) {
    W.Masked = true;
    AtcPortControllerEvent(&Port);
  }
}

static void Cable(uint32_t status, uint32_t data) {
  if ((status ^ W.Status) & PLUG)
    W.PlugEvent = true;
  if (data != W.Data || (data & PULSE))
    W.DataEvent = true;
  W.Status = status;
  W.Data = data;
  Interrupt();
}

/* Out and in between two reads. */
static void Replug(uint32_t status, uint32_t data) {
  Cable(0, 0);
  Cable(status, data);
}

static uint64_t OpNow(void *c) {
  (void)c;
  return Clock;
}

static bool OpRead(void *c, ATC_CONTROLLER *out) {
  (void)c;
  W.Reads++;
  Act();
  if (Fires(FaultRead))
    W.ReadsToFail = 1;
  if (Fires(FaultReadLong))
    W.ReadsToFail = 6;
  if (Fires(FaultReadHalf)) { /* cleared, then the bus fails */
    out->PlugEvent = W.PlugEvent;
    out->DataEvent = W.DataEvent;
    W.PlugEvent = W.DataEvent = false;
    return false;
  }
  if (W.ReadsToFail != 0) {
    W.ReadsToFail--;
    return false;
  }
  out->Status = W.Status;
  out->DataStatus = W.Data;
  out->PlugEvent = W.PlugEvent;
  out->DataEvent = W.DataEvent;
  W.PlugEvent = W.DataEvent = false;
  W.Data &= ~PULSE;
  return true;
}

static bool OpPhy(void *c, AXD_PHY_MODE mode, bool flipped) {
  (void)c;
  Act();
  CHECK(W.Power);
  CHECK(!W.Usb && !W.Running && !W.Routed);
  if (mode == AxdPhyOff) {
    W.Mode = mode;
    return true;
  }
  CHECK(W.Mode == AxdPhyOff);
  CHECK(!W.Claimed || !W.Available);
  /* A host that is still there would see its controller change. */
  CHECK(W.Host == HostNone || W.Host == HostComing ||
        !AtcPortIsRestored(&Port));
  CHECK(W.PhyFailedAt == 0 || Clock >= W.PhyFailedAt + 100 * MS);
  if (Fires(FaultPhy))
    W.PhyToFail = 1;
  if (Fires(FaultPhyTwice))
    W.PhyToFail = 2;
  if (W.PhyToFail != 0) {
    W.PhyToFail--;
    W.Mode = mode; /* half way */
    W.PhyFailedAt = Clock;
    return false;
  }
  W.Mode = mode;
  W.Flipped = flipped;
  return true;
}

static bool OpUsbUp(void *c, bool super) {
  (void)c;
  Act();
  CHECK(W.Power && W.Mode != AxdPhyOff && !W.Usb && W.Dart);
  CHECK(super == (W.Mode == AxdPhyUsb3 || W.Mode == AxdPhyUsb3Dp2));
  W.Usb = true;
  W.Super = super;
  return !Fires(FaultUsb);
}

static void OpUsbDown(void *c) {
  (void)c;
  Act();
  CHECK(W.Power && !W.Running && !W.Routed);
  /* Nobody may still read the registers: either no host, or it sleeps. */
  if (!Port.Asleep) {
    /* A host that is announced after 15 s finds nothing; it is sent away. */
    CHECK(W.Host == HostNone ||
          (W.Host == HostComing && F.Kind == FaultVeryLateHost));
    if (W.LastChildAccess != 0)
      CHECK(Clock >= W.LastChildAccess + 100 * MS);
  }
  W.Usb = false;
}

static bool OpHalted(void *c) {
  (void)c;
  Act();
  CHECK(W.Power && W.Usb); /* the registers of a block in reset hang */
  return !W.Running;
}

static void OpStop(void *c) {
  (void)c;
  Act();
  CHECK(W.Usb);
  if (!Port.Asleep) /* long after the last access */
    CHECK(W.Host == HostNone && Clock >= W.LastChildAccess + 60000 * MS);
  W.Running = W.Stuck = false;
}

static bool OpDart(void *c) {
  (void)c;
  Act();
  CHECK(W.Power && !W.Running);
  W.Dart = !Fires(FaultDart);
  return W.Dart;
}

static void OpReport(void *c, bool host) {
  (void)c;
  Act();
  W.Reports++;
  if (host) {
    CHECK(W.Usb && W.Dart && !W.Want);
    W.Want = true;
    if (W.Host == HostComing && F.Kind == FaultVeryLateHost)
      return; /* the one on its way */
    CHECK(W.Host == HostNone);
    if (Fires(FaultNoHost))
      return;
    W.Host = HostComing;
    W.HostAt = Clock + (Fires(FaultLateHost)       ? 8000 * MS
                        : Fires(FaultVeryLateHost) ? 40000 * MS
                                                   : 30 * MS);
  } else {
    /* Before the answer to the last report only after a long wait. */
    CHECK(W.Host != HostComing || Clock >= Port.ReportedAt + 5000 * MS);
    W.Want = false;
    if (W.Host == HostHere) {
      W.Host = HostLeaving;
      W.HostAt = Clock + (Fires(FaultHold) ? 30000 * MS : 50 * MS);
    }
  }
}

static bool OpRoute(void *c, uint32_t pipe) {
  (void)c;
  Act();
  CHECK(W.Mode == AxdPhyDp4 || W.Mode == AxdPhyUsb3Dp2);
  CHECK(!W.Routed && pipe == 0);
  if (Fires(FaultRoute))
    return false;
  W.Routed = true;
  return true;
}

static void OpUnroute(void *c) {
  (void)c;
  Act();
  CHECK(W.Routed && W.Power);
  W.Routed = false;
}

static bool OpRate(void *c, uint32_t mbps) {
  (void)c;
  Act();
  CHECK(W.Routed && (W.Mode == AxdPhyDp4 || W.Mode == AxdPhyUsb3Dp2));
  W.Rate = mbps;
  return true;
}

static void OpEvent(void *c, const ATC_EVENT *e) {
  (void)c;
  CHECK(W.Listener);
  switch (e->Kind) {
  case AtcEventAvailable:
    CHECK(!W.Available && e->Epoch > W.Epoch);
    CHECK(e->Value == (W.Mode == AxdPhyDp4 ? 4u : 2u));
    W.Available = true;
    W.Going = W.Hpd = W.Claimed = false; /* an old claim ended with its epoch */
    W.Epoch = e->Epoch;
    W.Lanes = e->Value;
    W.Offers++;
    break;
  case AtcEventHpd:
    CHECK(W.Available && e->Epoch == W.Epoch && W.Hpd != (e->Value != 0));
    W.Hpd = e->Value != 0;
    W.Levels++;
    break;
  case AtcEventHpdPulse:
    CHECK(W.Available && W.Hpd);
    W.Pulses++;
    break;
  case AtcEventGoing:
    CHECK(e->Epoch == Port.Epoch);
    CHECK(e->Deadline > Clock || (!Port.Asleep && F.Kind == FaultShortSleep));
    if (!W.Available)
      break;
    W.Available = false;
    W.Going = true;
    W.ReleaseAt = Fires(FaultSilent) ? 0 : Clock + 20 * MS;
    break;
  case AtcEventAnswer:
    W.Answers++;
    W.LastOk = e->Value != 0;
    break;
  default:
    CHECK(false);
  }
}

static const ATC_PORT_OPS Ops = {OpNow,    OpRead,   OpPhy,    OpUsbUp,
                                 OpUsbDown, OpHalted, OpStop,   OpDart,
                                 OpReport, OpRoute,  OpUnroute, OpRate,
                                 OpEvent};

static bool Ask(ATC_REQUEST_KIND kind, uint32_t epoch, uint32_t value,
                AXD_PHY_OP_KIND op) {
  ATC_REQUEST request;
  uint32_t answers = W.Answers;

  memset(&request, 0, sizeof(request));
  request.Kind = kind;
  request.Epoch = epoch;
  request.Id = ++W.NextId;
  request.Value = value;
  request.Link.Kind = op;
  request.Link.Value = value;
  AtcPortRequest(&Port, &request);
  CHECK(W.Answers == answers + 1u);
  return W.LastOk;
}

/* The operating system and the display driver do their part. */
static bool World(void) {
  if (Port.Asleep && (W.Host == HostComing || W.Host == HostLeaving))
    return false; /* devices are not started or removed meanwhile */
  if (W.Host == HostComing && Clock >= W.HostAt) {
    W.Host = HostHere;
    W.Hosts++;
    /* Its driver starts the controller and reads registers. */
    if (Port.UsbUp && W.Usb) {
      W.Running = true;
      W.LastChildAccess = Clock;
    } else {
      CHECK(F.Kind == FaultVeryLateHost && F.Hit);
    }
    AtcPortRole(&Port, true); /* stays until it is told to go again */
    return true;
  }
  if (W.Host == HostLeaving && Clock >= W.HostAt) {
    W.Host = HostNone;
    if (W.Usb)
      W.LastChildAccess = Clock;
    if (Fires(FaultRunning))
      W.Stuck = true;
    W.Running = W.Running && W.Stuck;
    AtcPortRole(&Port, false);
    return true;
  }
  if (W.Going && W.ReleaseAt != 0 && Clock >= W.ReleaseAt) {
    W.Going = false;
    if (W.Claimed)
      CHECK(Ask(AtcRequestRelease, W.Epoch, 0, 0));
    W.Claimed = false;
    return true;
  }
  if (W.Available && W.Hpd && !W.Claimed) {
    uint32_t tries = 0;

    while (!Ask(AtcRequestAcquire, W.Epoch, 0, 0))
      CHECK(++tries < 3 && F.Hit);
    W.Claimed = true;
    CHECK(Ask(AtcRequestLink, W.Epoch, W.Lanes, AxdPhyOpSetLanes));
    CHECK(!Ask(AtcRequestLink, W.Epoch, W.Lanes + 1u, AxdPhyOpSetLanes));
    CHECK(Ask(AtcRequestLink, W.Epoch, 5400, AxdPhyOpSetLinkRate));
    CHECK(!Ask(AtcRequestLink, W.Epoch - 1u, 5400, AxdPhyOpSetLinkRate));
    CHECK(W.Rate == 5400);
    return true;
  }
  return false;
}

static uint64_t WorldNext(void) {
  uint64_t next = 0;

  if (W.Host == HostComing || W.Host == HostLeaving)
    next = W.HostAt;
  if (W.Going && W.ReleaseAt != 0 && (next == 0 || W.ReleaseAt < next))
    next = W.ReleaseAt;
  return next;
}

/* A fault between any two operations. */
static bool SleepNow;
static void Act(void) {
  uint32_t status = W.Status, data = W.Data & ~PULSE;

  Steps++;
  CHECK(!Port.Asleep || W.Power);
  if (Fires(FaultUnplug))
    Cable(0, 0);
  if ((status & PLUG) == 0)
    status = PLUG | HOSTROLE, data = USB3;
  if (Fires(FaultReplug))
    Replug(status, data);
  if (Fires(FaultFlip))
    Replug(status ^ FLIP, data);
  if (Fires(FaultOther))
    Replug(status, data == USB2 ? USB3 : USB2);
  if (Fires(FaultSleep) || Fires(FaultShortSleep))
    SleepNow = true;
}

static uint64_t RunOnce(void) {
  uint64_t next = AtcPortRun(&Port);

  if (!Port.ReadFailed)
    W.Masked = false;
  if (W.PlugEvent || W.DataEvent)
    Interrupt(); /* the line is still active */
  return Port.ControllerEvent && !Port.ReadFailed ? Clock : next;
}

/* The operating system sends its devices to sleep first, then the port. */
static void Nap(void) {
  uint32_t guard = 0;
  bool shortNap = F.Kind == FaultShortSleep;

  SleepNow = false;
  W.Running = W.Stuck = false;
  AtcPortSleep(&Port);
  while (!AtcPortIsOff(&Port) && !(shortNap && guard == F.At % 2)) {
    uint64_t next = RunOnce();

    CHECK(++guard < 100);
    while (World())
      ;
    if (!AtcPortIsOff(&Port)) {
      CHECK(next != 0);
      Clock = next > Clock ? next : Clock + 1;
    }
  }
  if (!shortNap) {
    CHECK(!W.Usb && !W.Routed && W.Mode == AxdPhyOff);
    W.Power = false;
    W.Dart = false;
    Clock += 3000 * MS;
    W.Power = true;
  } else { /* the driver takes the hardware over in any state */
    W.Usb = W.Routed = false;
    W.Mode = AxdPhyOff;
  }
  AtcPortWake(&Port);
  guard = 0;
  while (!AtcPortIsRestored(&Port)) {
    uint64_t next = RunOnce();

    CHECK(++guard < 100);
    if (!AtcPortIsRestored(&Port))
      Clock = next > Clock ? next : Clock + 1;
  }
  /* The driver of a host that still exists goes on with its controller. */
  if (W.Host == HostHere || W.Host == HostLeaving) {
    CHECK(W.Usb);
    W.Running = W.Usb;
    W.LastChildAccess = Clock;
  }
}

static void Pump(uint64_t time) {
  uint64_t end = Clock + time;
  uint32_t guard = 0;

  for (;;) {
    uint64_t next = RunOnce(), other;

    CHECK(++guard < 100000);
    if (SleepNow) {
      Nap();
      continue;
    }
    if (World())
      continue;
    other = WorldNext();
    if (other != 0 && (next == 0 || other < next))
      next = other;
    if (next == 0 || next > end) {
      Clock = end;
      return;
    }
    Clock = next > Clock ? next : Clock + 1;
  }
}

/* ---- lives ---------------------------------------------------------------- */

static void Begin(uint64_t poll) {
  ATC_PORT_CONFIG config = {&AxdHpmProfileCd321x, true, poll};

  memset(&W, 0, sizeof(W));
  Clock = 1000 * MS;
  Steps = 0;
  SleepNow = false;
  W.Power = true;
  AtcPortInit(&Port, &config, &Ops, NULL);
}

static void Listen(bool listener) {
  if (!listener)
    W.Claimed = W.Available = W.Going = false;
  AtcPortListen(&Port, listener);
  W.Listener = listener;
}

/* What must be true when everything has come to rest. */
static void Settled(void) {
  AXD_HPM_PORT_STATUS status;
  AXD_PHY_MODE mode;

  Pump(120000 * MS);
  AxdHpmDecodeStatus(&AxdHpmProfileCd321x, W.Status, W.Data, &status);
  mode = AtcPortMode(&status, true);
  CHECK(!W.PlugEvent && !W.DataEvent && !Port.ReadFailed);
  if (Port.Failures >= 2) { /* resting */
    CHECK(F.Kind == FaultPhyTwice && F.Hit);
    CHECK(Port.Wait == AtcWaitResting && AtcPortIsOff(&Port));
    mode = AxdPhyOff;
  } else {
    CHECK(Port.Wait == AtcWaitNothing);
  }
  CHECK(W.Mode == mode && Port.Now.Mode == mode);
  CHECK(W.Usb == (mode != AxdPhyOff) && W.Want == W.Usb);
  if (mode == AxdPhyOff) {
    CHECK(W.Host == HostNone && !W.Running && !W.Routed && !W.Available);
    return;
  }
  CHECK(W.Flipped == ((W.Status & FLIP) != 0));
  if (W.Host == HostNone)
    CHECK(F.Kind == FaultNoHost && F.Hit);
  else
    CHECK(W.Host == HostHere && W.Running);
  if (W.Listener && AtcPortLanes(mode) != 0) {
    CHECK(W.Available && W.Lanes == AtcPortLanes(mode));
    CHECK(W.Hpd == ((W.Data & LEVEL) != 0));
    CHECK(W.Claimed == W.Hpd && W.Routed == W.Claimed);
  } else {
    CHECK(!W.Available && !W.Routed);
  }
}

static void Life(void) {
  Begin(0);
  Pump(100 * MS);
  Cable(PLUG | HOSTROLE, USB2); /* a mouse */
  Pump(2000 * MS);
  Cable(0, 0);
  Pump(2000 * MS);
  Listen(true);
  /* A dock: first USB, then the display mode, then the monitor. */
  Cable(PLUG | HOSTROLE | FLIP, USB3);
  Pump(200 * MS);
  Cable(PLUG | HOSTROLE | FLIP, USB3 | DP(PIN_D));
  Pump(1500 * MS);
  Cable(PLUG | HOSTROLE | FLIP, USB3 | DP(PIN_D) | LEVEL);
  Pump(500 * MS);
  Cable(PLUG | HOSTROLE | FLIP, USB3 | DP(PIN_D) | LEVEL | PULSE);
  Pump(500 * MS);
  Cable(PLUG | HOSTROLE | FLIP, USB3 | DP(PIN_D));
  Pump(300 * MS);
  Cable(PLUG | HOSTROLE | FLIP, USB3 | DP(PIN_D) | LEVEL);
  Pump(1000 * MS);
  /* The same dock changes to four lanes. */
  Cable(PLUG | HOSTROLE | FLIP, USB2 | DP(PIN_C) | LEVEL);
  Pump(3000 * MS);
  Cable(0, 0);
  Pump(3000 * MS);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
}

static void Clean(void) {
  Where = "clean";
  Life();
  CHECK(Steps > 30);
  Settled();
  CHECK(W.Hosts == 4 && W.Offers == 3 && W.Pulses == 1 && W.Reports == 7);
  Cable(0, 0);
  Settled();
  CHECK(W.Host == HostNone && W.Reports == 8);
}

static void Sweep(FAULT kind, const char *name) {
  static char where[40];
  uint32_t n;

  for (n = 1;; n++) {
    memset(&F, 0, sizeof(F));
    F.Kind = kind;
    F.At = n;
    snprintf(where, sizeof(where), "%s %u", name, n);
    Where = where;
    Life();
    if (!F.Hit)
      break;
    Settled();
    /* The port still works afterwards. */
    Cable(0, 0);
    Settled();
    Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
    Settled();
    CHECK(W.Host == HostHere || (F.Kind == FaultNoHost && F.Seen == F.At));
    Cable(0, 0);
    Settled();
  }
  printf("%s: %u places\n", name, n - 1u);
  fflush(stdout);
  CHECK(n > 1);
  memset(&F, 0, sizeof(F));
}

/* ---- single stories -------------------------------------------------------- */

static void Policy(void) {
  static const struct {
    uint32_t status, data;
    bool display;
    AXD_PHY_MODE mode;
  } row[] = {
      {0, 0, true, AxdPhyOff},
      {PLUG, 0, true, AxdPhyOff},                           /* a charger */
      {PLUG | HOSTROLE, USB3 | 0x80, true, AxdPhyOff},      /* we are device */
      {PLUG | HOSTROLE, USB2, true, AxdPhyUsb2},
      {PLUG | HOSTROLE, USB3, true, AxdPhyUsb3},
      {PLUG | HOSTROLE, USB3 | DP(PIN_D), true, AxdPhyUsb3Dp2},
      {PLUG | HOSTROLE, USB3 | DP(PIN_D), false, AxdPhyUsb3},
      {PLUG | HOSTROLE, USB2 | DP(PIN_C), true, AxdPhyDp4},
      {PLUG | HOSTROLE, USB2 | DP(PIN_E), true, AxdPhyDp4},
      {PLUG | HOSTROLE, USB2 | DP(PIN_C), false, AxdPhyUsb2},
      {PLUG | HOSTROLE, USB3 | DP(0u), true, AxdPhyUsb3},       /* F */
      {PLUG | HOSTROLE, USB2 | DP(2u), true, AxdPhyUsb2},       /* A */
      {PLUG | HOSTROLE, USB3 | DP(PIN_D) | 1u << 16, true, AxdPhyUsb3},
      {PLUG | HOSTROLE, USB3 | DP(PIN_D) | 1u << 23, true, AxdPhyUsb3},
      /* Recorded on hardware, EXP2396. */
      {0x108282ff, 0x00008573, true, AxdPhyUsb3Dp2},
  };

  Where = "policy";
  for (size_t i = 0; i < sizeof(row) / sizeof(row[0]); i++) {
    AXD_HPM_PORT_STATUS status;

    Steps = (uint32_t)i;
    AxdHpmDecodeStatus(&AxdHpmProfileCd321x, row[i].status, row[i].data,
                       &status);
    CHECK(AtcPortMode(&status, row[i].display) == row[i].mode);
  }
}

/* A cable that bounces for less than half a second never reaches the PHY. */
static void Bouncing(void) {
  Where = "bouncing";
  Begin(0);
  for (uint32_t i = 0; i < 20; i++) {
    Cable(PLUG | HOSTROLE, USB3);
    Pump(400 * MS);
    Cable(0, 0);
    Pump(50 * MS);
  }
  CHECK(W.Reports == 0 && W.Mode == AxdPhyOff);
  Settled();
}

/* The reports of the controller are read once per second. */
static void Polling(void) {
  Where = "polling";
  Begin(1000 * MS);
  W.Masked = true; /* no interrupt reaches us */
  W.Status = PLUG | HOSTROLE;
  W.Data = USB3;
  for (uint32_t i = 0; i < 30; i++) {
    W.Masked = true;
    Clock += 100 * MS;
    (void)AtcPortRun(&Port);
    while (World())
      ;
  }
  CHECK(W.Host == HostHere && W.Running);
}

/* A program holds a USB disk for ten minutes. */
static void Held(void) {
  uint32_t offers;

  Where = "held";
  Begin(0);
  Listen(true);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
  CHECK(W.Claimed && W.Host == HostHere);
  offers = W.Offers;
  Cable(PLUG | HOSTROLE, USB2 | DP(PIN_C) | LEVEL);
  Pump(540 * MS); /* debounce, release of the display */
  CHECK(W.Host == HostLeaving);
  W.HostAt = Clock + 600000 * MS;
  Pump(500000 * MS);
  CHECK(W.Mode == AxdPhyUsb3Dp2 && W.Running && Port.Wait == AtcWaitRemoval);
  CHECK(!W.Available && !W.Routed && W.Offers == offers);
  Pump(200000 * MS);
  CHECK(W.Mode == AxdPhyDp4 && W.Offers == offers + 1u && W.Routed);
  Settled();
}

/* The mode changes and changes back while a program still holds the host. */
static void HeldAndBack(void) {
  Where = "held and back";
  Begin(0);
  Listen(true);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
  Cable(PLUG | HOSTROLE, USB2 | DP(PIN_C) | LEVEL);
  Pump(540 * MS);
  CHECK(W.Host == HostLeaving);
  W.HostAt = Clock + 60000 * MS;
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(30000 * MS);
  CHECK(W.Host == HostLeaving && Port.Wait == AtcWaitRemoval);
  CHECK(W.Mode == AxdPhyUsb3Dp2 && W.Usb);
  Pump(31000 * MS);
  CHECK(W.Hosts == 2);
  Settled();
}

/* The monitor goes and comes between two reads. */
static void LostLevel(void) {
  uint32_t levels, offers;

  Where = "lost level";
  Begin(0);
  Listen(true);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
  levels = W.Levels;
  offers = W.Offers;
  CHECK(levels == 1 && W.Hpd);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D));
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Settled();
  CHECK(W.Levels == levels + 2u && W.Offers == offers && W.Pulses == 0);
  /* A pulse is not that, nor is an event of another kind. */
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL | PULSE);
  Settled();
  AtcPortControllerEvent(&Port);
  Settled();
  AtcPortControllerEvent(&Port);
  Settled();
  CHECK(W.Levels == levels + 2u && W.Pulses == 1);
  for (int i = 0; i < 2; i++) { /* the bit is still set from the last one */
    W.Data |= PULSE;
    W.DataEvent = true;
    Port.DataStatus = W.Data;
    Interrupt();
    Settled();
  }
  CHECK(W.Levels == levels + 2u && W.Pulses == 3);

  /* Before anybody listens it does not matter. */
  Begin(0);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D));
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(3000 * MS);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D));
  Pump(3000 * MS);
  Listen(true);
  Settled();
  CHECK(W.Levels == 0);
}

/* The same while the display driver has not released the port yet. */
static void BackWhileGoing(void) {
  uint32_t offers;

  Where = "back while going";
  for (uint64_t at = 480; at < 800; at += 10) {
    Steps = (uint32_t)at;
    Begin(0);
    Listen(true);
    Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
    Pump(3000 * MS);
    offers = W.Offers;
    Cable(PLUG | HOSTROLE, USB2 | DP(PIN_C) | LEVEL);
    Pump(at * MS);
    Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
    Settled();
    CHECK(W.Offers <= offers + (at < 600 ? 1u : 2u));
  }
}

/* The display driver comes late, goes, comes again. */
static void LateListener(void) {
  uint32_t epoch;

  Where = "late listener";
  Begin(0);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(5000 * MS);
  CHECK(W.Offers == 0 && W.Host == HostHere);
  Listen(true);
  Pump(100 * MS);
  CHECK(W.Offers == 1 && W.Claimed && W.Routed);
  epoch = W.Epoch;
  Listen(false);
  CHECK(!W.Routed);
  Pump(100 * MS);
  W.Epoch = 0;
  Listen(true);
  Pump(100 * MS);
  CHECK(W.Offers == 2 && W.Epoch == epoch && W.Routed);
  Listen(false);
  Cable(0, 0);
  Settled();
}

/* Requests at the wrong time. */
static void WrongRequests(void) {
  uint32_t epoch;

  Where = "wrong requests";
  Begin(0);
  Listen(true);
  CHECK(!Ask(AtcRequestAcquire, 0, 0, 0));
  CHECK(!Ask(AtcRequestAcquire, 1, 0, 0));
  CHECK(Ask(AtcRequestRelease, 1, 0, 0));
  CHECK(!Ask((ATC_REQUEST_KIND)9, 1, 0, 0));
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D));
  Pump(3000 * MS);
  CHECK(W.Available && !W.Claimed);
  epoch = W.Epoch;
  CHECK(Ask(AtcRequestRelease, epoch, 0, 0)); /* nothing to release */
  CHECK(!Ask(AtcRequestLink, epoch, 5400, AxdPhyOpSetLinkRate));
  CHECK(Ask(AtcRequestAcquire, epoch, 0, 0) && W.Routed);
  CHECK(Ask(AtcRequestAcquire, epoch, 0, 0)); /* the same again */
  CHECK(!Ask(AtcRequestAcquire, epoch, 1, 0));
  CHECK(!Ask(AtcRequestLink, epoch, 1, AxdPhyOpNone));
  CHECK(Ask(AtcRequestLink, epoch, 0, AxdPhyOpSetLinkRate));
  CHECK(Ask(AtcRequestRelease, epoch, 0, 0) && !W.Routed);
  /* While the port takes the display away nothing new begins. */
  CHECK(Ask(AtcRequestAcquire, epoch, 0, 0));
  W.Claimed = true;
  Cable(0, 0);
  RunOnce();
  CHECK(W.Going && Port.Going);
  CHECK(!Ask(AtcRequestAcquire, epoch, 0, 0));
  CHECK(!Ask(AtcRequestLink, epoch, 8100, AxdPhyOpSetLinkRate));
  Pump(3000 * MS);
  CHECK(AtcPortIsOff(&Port) && !Ask(AtcRequestAcquire, epoch, 0, 0));
  Settled();
}

/* Another dock of the same kind between two reads, and the first read of it
 * fails after the events were cleared: still a new cable. */
static void ReplugHalfRead(void) {
  uint32_t hosts;

  Where = "replug, half read";
  Begin(0);
  Listen(true);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(5000 * MS);
  CHECK(W.Hosts == 1 && W.Offers == 1);
  hosts = W.Hosts;
  F.Kind = FaultReadHalf;
  F.At = 1;
  F.Seen = 0;
  Replug(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Settled();
  CHECK(F.Hit && W.Hosts == hosts + 1u && W.Offers == 2);
  memset(&F, 0, sizeof(F));
}

/* The bus fails while everything runs: nothing changes, and interrupts do not
 * make the retries faster. */
static void BusFails(void) {
  uint32_t reads;

  Where = "bus fails";
  Begin(0);
  Listen(true);
  Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
  Pump(5000 * MS);
  W.ReadsToFail = 100;
  reads = W.Reads;
  for (uint32_t i = 0; i < 1000; i++) {
    AtcPortControllerEvent(&Port);
    Pump(10 * MS);
  }
  CHECK(W.Reads - reads < 15);
  CHECK(W.Hosts == 1 && W.Offers == 1 && W.Reports == 1 && W.Routed);
  /* After a sleep the controller is asked at once. */
  W.Running = false;
  AtcPortSleep(&Port);
  RunOnce();
  Pump(1000 * MS);
  AtcPortWake(&Port);
  W.ReadsToFail = 0;
  RunOnce();
  CHECK(!Port.ReadFailed && W.Usb);
  W.Running = true;
  Settled();
}

/* Back to sleep before the port was restored: the host still needs it later. */
static void SleepTwice(void) {
  Where = "sleep twice";
  Begin(0);
  Cable(PLUG | HOSTROLE, USB3);
  Pump(5000 * MS);
  W.Running = false;
  AtcPortSleep(&Port);
  Pump(1000 * MS);
  AtcPortWake(&Port);
  W.PhyToFail = 1;
  RunOnce();
  CHECK(!AtcPortIsRestored(&Port) && !W.Usb);
  AtcPortSleep(&Port);
  Pump(1000 * MS);
  CHECK(AtcPortIsOff(&Port));
  AtcPortWake(&Port);
  CHECK(!AtcPortIsRestored(&Port));
  Pump(200 * MS);
  CHECK(W.Usb && W.Super && W.Host == HostHere);
  W.Running = true;
  Settled();
  CHECK(W.Hosts == 1);
}

/* A host appears long after its cable went, stays a while, and the next cable
 * comes shortly before or after it. */
static void StrayHost(void) {
  for (uint64_t at = 38000; at < 42000; at += 50) {
    Where = "stray host";
    Steps = (uint32_t)at;
    Begin(0);
    memset(&F, 0, sizeof(F));
    F.Kind = FaultVeryLateHost;
    F.At = 1;
    Cable(PLUG | HOSTROLE, USB3);
    Pump(1000 * MS);
    CHECK(F.Hit && W.Host == HostComing);
    Cable(0, 0);
    Pump((at - 1000) * MS);
    Cable(PLUG | HOSTROLE, USB3);
    Settled();
    CHECK(W.Host == HostHere && W.Running);
  }
  memset(&F, 0, sizeof(F));
}

/* Asleep with a dock, awake with nothing, with another device, or the same. */
static void Asleep(void) {
  for (uint32_t story = 0; story < 4; story++) {
    uint32_t hosts, offers;

    Where = "asleep";
    Steps = story;
    Begin(0);
    Listen(true);
    Cable(PLUG | HOSTROLE, USB3 | DP(PIN_D) | LEVEL);
    Pump(5000 * MS);
    CHECK(W.Host == HostHere && W.Claimed);
    hosts = W.Hosts;
    offers = W.Offers;
    W.Running = false;
    AtcPortSleep(&Port);
    Pump(1000 * MS);
    CHECK(AtcPortIsOff(&Port) && W.Host == HostHere && !W.Routed);
    W.Power = W.Dart = false;
    if (story == 1)
      Cable(0, 0);
    if (story == 2)
      Replug(PLUG | HOSTROLE, USB2);
    if (story == 3)
      W.PhyToFail = 2; /* the PHY does not come back */
    Clock += 100000 * MS;
    W.Power = true;
    AtcPortWake(&Port);
    while (!AtcPortIsRestored(&Port)) {
      uint64_t next = RunOnce();

      Clock = next > Clock ? next : Clock + 1;
    }
    if (story == 3) { /* the host is told to go, its registers are gone */
      CHECK(!W.Usb);
      F.Kind = FaultPhyTwice;
      F.Hit = true;
      Settled();
      CHECK(W.Host == HostNone && Port.Wait == AtcWaitResting);
      Cable(0, 0);
      Settled();
      memset(&F, 0, sizeof(F));
      continue;
    }
    /* The host finds its controller, also when it has to go again. */
    CHECK(W.Usb && W.Super);
    CHECK(story != 0 || W.Host == HostHere);
    CHECK(W.Host == HostHere || W.Host == HostLeaving);
    W.Running = true;
    W.LastChildAccess = Clock;
    Settled();
    CHECK(W.Hosts == hosts + (story == 2));
    CHECK(W.Offers == offers + (story == 0));
  }
}

int main(void) {
  Policy();
  Clean();
  Bouncing();
  Polling();
  Held();
  LateListener();
  WrongRequests();
  ReplugHalfRead();
  BusFails();
  SleepTwice();
  HeldAndBack();
  BackWhileGoing();
  LostLevel();
  StrayHost();
  Asleep();
  Sweep(FaultRead, "failed read");
  Sweep(FaultReadLong, "six failed reads");
  Sweep(FaultReadHalf, "half read");
  Sweep(FaultPhy, "PHY");
  Sweep(FaultPhyTwice, "PHY twice");
  Sweep(FaultUsb, "USB controller");
  Sweep(FaultDart, "DART");
  Sweep(FaultRoute, "route");
  Sweep(FaultRunning, "does not halt");
  Sweep(FaultSilent, "no release");
  Sweep(FaultHold, "held host");
  Sweep(FaultNoHost, "no host");
  Sweep(FaultLateHost, "late host");
  Sweep(FaultVeryLateHost, "very late host");
  Sweep(FaultUnplug, "unplug");
  Sweep(FaultReplug, "replug");
  Sweep(FaultFlip, "flip");
  Sweep(FaultOther, "other device");
  Sweep(FaultSleep, "sleep");
  Sweep(FaultShortSleep, "short sleep");
  printf("OK\n");
  return 0;
}
