/* SPDX-License-Identifier: MIT */
#include "display_ext_pipe.h"

#include <string.h>

#define MS 1000ull
#define MONITOR_LIMIT (6000 * MS) /* from the plug to its mode list */
#define RETRY_PAUSE (1000 * MS)
#define STABLE (60000 * MS)
#define MAX_TRIES 3u     /* starts, mode sets, sends of one picture */
#define MONITOR_TRIES 2u /* with one start */
#define GOING_MARGIN (50 * MS) /* for the port, before its own deadline */
#define BLACK (1ull << 63)     /* cookies that are not flips */

static uint64_t Now(const DEX_PIPE *p) { return p->Ops->Now(p->Context); }

static bool Same(const DEX_MODE *a, const DEX_MODE *b) {
  return a->On == b->On &&
         (!a->On || (a->Timing == b->Timing && a->Color == b->Color));
}

static bool Usable(const DEX_PIPE *p) { return p->Running && !p->Dead; }

void DexPipeInit(DEX_PIPE *p, const DEX_PIPE_OPS *ops, void *context,
                 DCP_CORE *core, uint32_t port, uint32_t maxRate) {
  memset(p, 0, sizeof(*p));
  p->Ops = ops;
  p->Context = context;
  p->Core = core;
  p->Port = port;
  p->MaxRate = maxRate;
  p->Hidden = true;
  p->Visible = true;
}

/* ---- the picture range ----------------------------------------------------- */

/* False: the pipe may still read pictures. */
static bool Hide(DEX_PIPE *p) {
  p->Open = false;
  p->Black = 0;
  if (p->Hidden)
    return true;
  if (!p->Ops->Hide(p->Context))
    return false;
  p->Hidden = true;
  p->Ops->Released(p->Context, DexReleaseHidden);
  return true;
}

/* ---- restart --------------------------------------------------------------- */

static void Gone(DEX_PIPE *p) {
  if (p->Monitor == DexMonitorPresent) {
    p->Counts.Losses++;
    p->Ops->Monitor(p->Context, false);
  }
  p->Monitor = DexMonitorNone;
  p->MonitorBy = 0;
  p->ModesNew = false;
  p->EdidAsked = false;
  p->EdidDone = false;
}

static void Drop(DEX_PIPE *p) {
  if (p->Want.On)
    p->Dropped = true;
  p->Want.On = false;
}

static void EndCommit(DEX_PIPE *p, bool done) {
  if (!p->CommitPending)
    return;
  p->CommitPending = false;
  if (done) {
    p->Want = p->Commit;
    p->Dropped = false;
  } else {
    p->Counts.Aborted++;
  }
  p->Ops->Committed(p->Context, p->CommitId, done);
}

static void FreePort(DEX_PIPE *p) {
  if (p->PortHeld)
    p->Ops->Release(p->Context, p->Epoch);
  p->PortHeld = false;
  p->PortOffered = false;
  p->Plugged = false;
  p->GoingBy = 0;
}

/* The coprocessor is stopped by a reset and all it was asked for ends. */
static void Reset(DEX_PIPE *p) {
  DCP_EVENT unused;
  bool hidden = Hide(p);
  /* Off: a coprocessor that was never started, or is stopped already. */
  bool stopped = p->Core->State == DcpCoreOff ||
                 DcpCoreReset(p->Core) == DcpOk;

  while (DcpCoreNextEvent(p->Core, &unused)) /* nothing of it counts now */
    ;
  /* The reset may have cured what kept the first one from being confirmed. */
  if (!hidden)
    hidden = Hide(p);
  if (!hidden) {
    p->Hidden = true;
    p->Ops->Released(p->Context, DexReleaseExpired);
  }
  if (!stopped || !hidden)
    p->Dead = true; /* no second try on a pipe in an unknown state */
  p->Ready = false;
  p->Known = false;
  p->Setting = false;
  p->Powering = false;
  p->Late = false;
  p->Flood = false; /* nobody can set it before the next start */
  Gone(p);
  EndCommit(p, !p->Commit.On);
  if (p->Dead)
    FreePort(p);
}

static void Restart(DEX_PIPE *p) {
  uint64_t now = Now(p);

  /* One failure after a long time of work is no reason to give up. */
  if (p->PresentAt != 0 && now - p->PresentAt > STABLE)
    p->Tries = 0;
  p->PresentAt = 0;
  p->Counts.Restarts++;
  Reset(p);
  p->RetryAt = now + RETRY_PAUSE;
}

static bool StartCore(DEX_PIPE *p) {
  /* Without a port there is nothing to show: the coprocessor stays off. */
  if (p->Core->State != DcpCoreOff || !p->PortOffered || p->Tries >= MAX_TRIES)
    return false;
  if (p->Tries != 0 && Now(p) < p->RetryAt)
    return false;
  p->Tries++;
  p->RetryAt = Now(p) + RETRY_PAUSE;
  if (DcpCoreStart(p->Core) != DcpOk) {
    if (p->Core->State != DcpCoreOff)
      Restart(p);
    return true;
  }
  if (!p->Ranged && !p->Ops->MapRange(p->Context))
    Restart(p);
  else
    p->Ranged = true;
  return true;
}

/* ---- port and monitor ------------------------------------------------------ */

static bool Queued(DEX_PIPE *p, DCP_STATUS status) {
  if (status == DcpOk)
    return true;
  Restart(p); /* the queue has room for all we ever ask at once */
  return false;
}

static bool Leave(DEX_PIPE *p) {
  if (!Hide(p)) {
    Restart(p);
    return true;
  }
  Gone(p);
  p->Known = false;
  if (p->Core->Connected && Queued(p, DcpCoreDisconnect(p->Core)))
    p->Monitor = DexMonitorLeaving;
  return true;
}

static bool PortStep(DEX_PIPE *p) {
  uint64_t now = Now(p);

  if (p->GoingBy != 0) {
    if (p->Monitor != DexMonitorNone && p->Monitor != DexMonitorLeaving)
      return Leave(p);
    if (p->Monitor == DexMonitorLeaving && now < p->GoingBy)
      return false;
    if (p->Monitor == DexMonitorLeaving) {
      FreePort(p); /* in time, whatever the coprocessor does */
      Restart(p);
    } else {
      FreePort(p);
    }
    return true;
  }
  if (!p->Ready)
    return StartCore(p);
  if (p->PortOffered && !p->PortHeld && p->Monitor == DexMonitorNone) {
    p->PortHeld = p->Ops->Acquire(p->Context, p->Epoch);
    if (!p->PortHeld)
      p->PortOffered = false; /* it has moved on: a new offer will come */
    return true;
  }
  return false;
}

static bool MonitorStep(DEX_PIPE *p) {
  uint64_t now = Now(p);

  switch (p->Monitor) {
  case DexMonitorNone:
    if (!p->PortHeld || !p->Plugged || p->NoMonitor)
      return false;
    if (p->MonitorTries >= MONITOR_TRIES) {
      /* The firmware may have lost its way without a sign of it. */
      if (p->Tries < MAX_TRIES)
        Restart(p);
      else
        p->NoMonitor = true; /* until the next plug */
      p->MonitorTries = 0;
      return true;
    }
    if (DcpCoreConnect(p->Core, p->Port, p->Lanes, p->MaxRate) != DcpOk) {
      p->NoMonitor = true; /* the table or the port says nonsense */
      return true;
    }
    p->MonitorTries++;
    p->Monitor = DexMonitorConnecting;
    p->MonitorBy = now + MONITOR_LIMIT;
    p->ModesNew = false;
    return true;
  case DexMonitorConnecting:
  case DexMonitorReading:
    if (!p->Plugged || now >= p->MonitorBy)
      return Leave(p);
    if (p->Monitor == DexMonitorConnecting)
      return false;
    if (!p->EdidAsked) {
      if (p->Core->TimingCount == 0)
        return false;
      p->EdidAsked = Queued(p, DcpCoreReadEdid(p->Core));
      return true;
    }
    if (!p->EdidDone)
      return false;
    /* Without an EDID the mode list alone is enough. */
    p->Monitor = DexMonitorPresent;
    p->MonitorBy = 0;
    p->MonitorTries = 0;
    p->PresentAt = now;
    p->ModesNew = false;
    p->Ops->Monitor(p->Context, true);
    return true;
  case DexMonitorPresent:
    if (!p->Plugged)
      return Leave(p);
    if (!p->ModesNew)
      return false;
    p->ModesNew = false;
    if (p->Core->TimingCount == 0)
      return Leave(p);
    p->Ops->Monitor(p->Context, true); /* perhaps another list */
    return true;
  default:
    return false;
  }
}

/* ---- mode ------------------------------------------------------------------ */

static bool ModeStep(DEX_PIPE *p) {
  const DEX_MODE *goal = p->CommitPending ? &p->Commit : &p->Want;

  if (p->CommitPending && !p->Commit.On) {
    if (!Hide(p))
      Restart(p); /* ends it */
    else
      EndCommit(p, true);
    return true;
  }
  if (p->CommitPending && p->Monitor != DexMonitorPresent) {
    EndCommit(p, false);
    return true;
  }
  if (!p->Ready || p->Setting || p->Powering)
    return false;
  if (p->Known && !p->Core->ModeValid)
    p->Known = false;
  if (!goal->On || p->Monitor == DexMonitorNone ||
      (p->Asleep && !p->CommitPending)) {
    if (!p->Core->Powered)
      return false;
    if (!Hide(p)) {
      Restart(p);
      return true;
    }
    p->Known = false;
    p->Powering = Queued(p, DcpCorePowerOff(p->Core));
    return true;
  }
  if (p->Monitor != DexMonitorPresent)
    return false;
  if (p->Known && Same(&p->Have, goal)) {
    if (!p->CommitPending)
      return false;
    if (!Hide(p)) /* the old pictures go with the old route */
      Restart(p);
    else
      EndCommit(p, true);
    return true;
  }
  if (!Hide(p)) {
    Restart(p);
    return true;
  }
  p->Known = false;
  if (p->SetTries++ >= MAX_TRIES) {
    p->SetTries = 0;
    Restart(p);
    return true;
  }
  p->Set = *goal;
  if (!p->Core->Powered && !Queued(p, DcpCorePowerOn(p->Core)))
    return true;
  p->Setting = Queued(p, DcpCoreSetMode(p->Core, goal->Timing, goal->Color));
  return true;
}

static void ModeDone(DEX_PIPE *p, DCP_STATUS status) {
  bool asked = p->CommitPending && Same(&p->Commit, &p->Set);

  p->Setting = false;
  p->Known = status == DcpOk && p->Core->ModeValid;
  p->Have = p->Set;
  if (p->Known) {
    p->SetTries = 0;
    return;
  }
  if (asked) {
    EndCommit(p, false);
  } else if (status == DcpInvalid) {
    /* It was possible once; do not try for ever.  Windows believes that this
     * mode is on the screen, so the monitor goes and comes back: then Windows
     * chooses again. */
    Drop(p);
    p->Unplugged = true;
  }
}

/* ---- pictures -------------------------------------------------------------- */

/*
 * The pictures become visible again.  The coprocessor may still show an old
 * address, so a black picture replaces that one first.
 */
static bool OpenStep(DEX_PIPE *p) {
  if (p->Open || !p->Known || p->CommitPending || p->Setting ||
      !p->Core->ModeValid || p->Monitor != DexMonitorPresent)
    return false;
  if (p->Black == 0) {
    uint64_t cookie = BLACK | ++p->Blacks;

    if (DcpCorePresent(p->Core, NULL, cookie) != DcpOk)
      return false;
    p->Black = cookie;
    return true;
  }
  /* Only the black one is left there. */
  if (p->Core->HeldCount != 1 || p->Core->Held[0].Cookie != p->Black ||
      !p->Core->Held[0].Reported)
    return false;
  p->Hidden = false; /* also if it is not confirmed */
  if (!p->Ops->Show(p->Context, &p->Address)) {
    Restart(p);
    return true;
  }
  p->Open = true;
  p->Ops->Opened(p->Context);
  p->Send = p->HasLast;
  return true;
}

static bool Send(DEX_PIPE *p) {
  const DEX_PICTURE *last = &p->Last;
  DCP_STATUS status = DcpInvalid;

  if (!last->Black && p->Visible) {
    DCP_FRAME frame;
    DCP_LAYER *layer = &frame.Layers[0];

    memset(&frame, 0, sizeof(frame));
    layer->Address = p->Address + last->Offset;
    layer->Format = last->Format;
    layer->Width = last->Width;
    layer->Height = last->Height;
    layer->Stride = last->Stride;
    layer->Source = last->Source;
    layer->Target = last->Target;
    status = DcpCorePresent(p->Core, &frame, last->Sequence);
    if (status == DcpBusy)
      return false; /* tried again in the next run */
  }
  /* What cannot be shown is black, but it is counted as shown. */
  if (status != DcpOk)
    status = DcpCorePresent(p->Core, NULL, last->Sequence);
  if (status != DcpOk)
    return false;
  p->Send = false;
  return true;
}

static bool Feed(DEX_PIPE *p) {
  DEX_PICTURE picture;

  if (!p->Open)
    return false;
  if (p->Ops->Take(p->Context, &picture)) {
    p->Last = picture;
    p->HasLast = true;
    p->Again = 0;
    p->Send = true;
  }
  return p->Send && Send(p);
}

static void PictureDone(DEX_PIPE *p, const DCP_EVENT *e) {
  if (e->Cookie & BLACK) {
    if (e->Cookie != p->Black)
      return;
    if (e->Status != DcpOk)
      p->Black = 0; /* once more; the core counts the misses */
    p->Work = true;
    return;
  }
  if (e->Status == DcpOk) {
    p->Ops->Shown(p->Context, e->Cookie);
  } else if (e->Status == DcpInvalid && p->Open &&
             e->Cookie == p->Last.Sequence && p->Again < MAX_TRIES) {
    p->Again++;
    p->Send = true;
  }
}

/* ---- events ---------------------------------------------------------------- */

static void Events(DEX_PIPE *p) {
  DCP_EVENT e;

  while (DcpCoreNextEvent(p->Core, &e)) {
    switch (e.Kind) {
    case DcpEventReady:
      p->Ready = true;
      break;
    case DcpEventFailed:
      p->Counts.Failures++;
      p->Counts.LastFailure = e.Value;
      break; /* the state of the core says it */
    case DcpEventHotPlug:
      if (e.Value == 0 && p->Monitor == DexMonitorPresent)
        p->Unplugged = true;
      break;
    case DcpEventModes:
      p->ModesNew = true;
      break;
    case DcpEventJobDone:
      switch (e.Job) {
      case DcpJobConnect:
        if (p->Monitor == DexMonitorConnecting) {
          if (e.Status == DcpOk && e.Value != 0)
            p->Monitor = DexMonitorReading;
          else
            p->MonitorBy = 0; /* no link: over at once */
        }
        break;
      case DcpJobDisconnect:
        if (p->Monitor == DexMonitorLeaving)
          p->Monitor = DexMonitorNone;
        break;
      case DcpJobReadEdid:
        p->EdidDone = true;
        break;
      case DcpJobSetMode:
        if (p->Setting)
          ModeDone(p, e.Status);
        break;
      case DcpJobPowerOff:
        p->Powering = false;
        break;
      default:
        break;
      }
      break;
    case DcpEventFrameDone:
      PictureDone(p, &e);
      continue; /* the usual case: nothing for PASSIVE level */
    default:
      continue;
    }
    p->Work = true;
  }
}

/* ---- wishes ----------------------------------------------------------------- */

void DexPipeStart(DEX_PIPE *p) {
  p->Running = true;
  p->Untried = true;
  p->Tries = 0;
  p->Work = true;
}

bool DexPipeStop(DEX_PIPE *p) {
  p->Running = false;
  Reset(p);
  FreePort(p);
  Drop(p);
  p->HasLast = false;
  return !p->Dead;
}

void DexPipePort(DEX_PIPE *p, uint32_t epoch, uint32_t lanes) {
  if (p->Dead)
    return;
  p->Epoch = epoch;
  p->Lanes = lanes;
  p->PortOffered = true;
  p->PortHeld = false; /* what we held was of an earlier epoch */
  p->Plugged = false;
  p->GoingBy = 0;
  p->NoMonitor = false;
  p->MonitorTries = 0;
  p->Tries = 0;
  p->Work = true;
}

void DexPipePlug(DEX_PIPE *p, uint32_t epoch, bool plugged) {
  if (!p->PortOffered || epoch != p->Epoch || plugged == p->Plugged)
    return;
  p->Plugged = plugged;
  p->NoMonitor = false;
  p->MonitorTries = 0;
  p->Tries = 0;
  p->Work = true;
}

void DexPipePulse(DEX_PIPE *p, uint32_t epoch) {
  if (p->PortOffered && epoch == p->Epoch)
    p->Counts.Pulses++; /* nothing here can read what the monitor wants */
}

void DexPipeGoing(DEX_PIPE *p, uint32_t epoch, uint64_t deadline) {
  uint64_t now = Now(p);

  if (!p->PortOffered || epoch != p->Epoch)
    return;
  p->GoingBy = deadline > now + GOING_MARGIN ? deadline - GOING_MARGIN : now;
  p->GoingBy += p->GoingBy == 0;
  p->Work = true;
}

void DexPipeCommit(DEX_PIPE *p, uint32_t id, const DEX_MODE *mode) {
  EndCommit(p, false);
  p->CommitId = id;
  p->Commit = *mode;
  p->CommitPending = true;
  p->HasLast = false; /* a picture of the old route */
  p->Send = false;
  p->Work = true;
  if (!Usable(p)) /* off is always true then */
    EndCommit(p, !mode->On);
}

void DexPipeVisible(DEX_PIPE *p, bool visible) {
  if (p->Visible == visible)
    return;
  p->Visible = visible;
  p->Send = p->HasLast;
  p->Work = true;
}

void DexPipeAsleep(DEX_PIPE *p, bool asleep) {
  if (p->Asleep == asleep)
    return;
  p->Asleep = asleep;
  p->HasLast = false; /* its memory may be another's when it wakes */
  p->Send = false;
  p->Work = true;
}

void DexPipeLate(DEX_PIPE *p) {
  p->Late = true;
  p->Work = true;
}

DEX_STAGE DexPipeStage(const DEX_PIPE *p) {
  if (p->Open)
    return DexStageOpen;
  if (p->Known)
    return DexStageMode;
  if (p->Monitor == DexMonitorPresent)
    return DexStagePresent;
  if (p->Monitor == DexMonitorReading)
    return DexStageReading;
  if (p->Monitor == DexMonitorConnecting)
    return DexStageLinking;
  if (p->PortHeld)
    return DexStageHeld;
  if (p->Ready)
    return DexStageReady;
  if (p->Core->State != DcpCoreOff && p->Core->State != DcpCorePoisoned)
    return DexStageCore;
  return p->PortOffered ? DexStagePort : DexStageNone;
}

/* ---- the run ----------------------------------------------------------------- */

static bool Step(DEX_PIPE *p) {
  if (!Usable(p))
    return false;
  if (p->Untried) {
    p->Untried = false;
    (void)DcpCoreReset(p->Core); /* the next step sees a failure (Poisoned) */
    return true;
  }
  if (p->Flood)
    p->Counts.Floods++;
  if (p->Late || p->Flood || p->Core->State == DcpCoreFailed ||
      p->Core->State == DcpCorePoisoned) {
    Restart(p);
    return true;
  }
  if (p->Unplugged) {
    p->Unplugged = false;
    if (p->Monitor == DexMonitorPresent)
      return Leave(p);
  }
  return PortStep(p) || (p->Ready && MonitorStep(p)) || ModeStep(p) ||
         OpenStep(p);
}

void DexPipeInterrupt(DEX_PIPE *p) {
  if (p->Core->Listening) {
    if (DcpCoreInterrupt(p->Core))
      return;
    /* Not read, the line stays up, and the DPC that could make room would
     * never run. */
    p->Flood = true;
    p->Ops->Silence(p->Context);
  } else if (p->Dead) {
    p->Ops->Silence(p->Context);
  }
  /* Else a start or a stop is going on, which empties the mailbox itself. */
}

static uint64_t Earlier(uint64_t a, uint64_t b) {
  return a == 0 || (b != 0 && b < a) ? b : a;
}

/* The next moment at which Step has something to do by itself. */
static uint64_t Deadline(const DEX_PIPE *p) {
  uint64_t next = 0;

  if (!Usable(p))
    return 0;
  if (p->GoingBy != 0)
    next = p->GoingBy;
  if (p->Monitor == DexMonitorConnecting || p->Monitor == DexMonitorReading)
    next = Earlier(next, p->MonitorBy != 0 ? p->MonitorBy : 1);
  if (p->Core->State == DcpCoreOff && p->PortOffered && p->Tries < MAX_TRIES)
    next = Earlier(next, p->RetryAt != 0 ? p->RetryAt : 1);
  return next;
}

uint64_t DexPipeRun(DEX_PIPE *p, bool passive) {
  uint64_t next = 0, own;
  uint32_t i;
  bool again = true;

  if (passive)
    p->Work = false;
  /* The limit only gives other work a chance: the result says "again". */
  for (i = 0; again && i < 32u; i++) {
    next = DcpCoreRun(p->Core, passive);
    Events(p);
    again = Feed(p);
    if (passive && Step(p))
      again = true;
  }
  if (passive)
    p->Work = again;
  own = Deadline(p);
  if ((p->Flood && !p->Dead) || (own != 0 && own <= Now(p) && !passive))
    p->Work = true;
  p->Passive = p->Work || p->Core->NeedPassive;
  if (again)
    return Now(p);
  return p->Passive ? next : Earlier(next, own);
}
