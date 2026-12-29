/* SPDX-License-Identifier: MIT */
/*
 * The life of a display pipe (display_ext_pipe.c) with the coprocessor model
 * behind real page tables, a panel, and Windows, which writes to a picture as
 * soon as it was told that a newer one is on the screen.
 *
 * Watched all the time: no such picture is read by the panel or can be read by
 * the pipe, and the panel never stands still for longer than a fixed time,
 * whatever the monitor does.
 */
#define ON_REGISTERS
#define main DcpModelMain
#include "dcp_model_test.c"
#undef main

#include "display_ext_pipe.h"

#define PICTURES 0xe00000000ull /* the model's memory never gets there */
#define PICTURE_SIZE 0x1400000ull /* 20 MiB, 3440x1440 */
#define BUFFERS 4u
#define PANEL 0u
#define SCREEN 1u
#define PANEL_PERIOD 16666ull
#define LATE_PERIODS 4u
/* Late, then the worker, then the next picture of the panel. */
#define PANEL_BOUND (LATE_PERIODS * 16700ull + 3 * PANEL_PERIOD)
#define COMMIT_LIMIT (2000 * MS)

static DEX_PIPE Pipe;

static bool Same(const DEX_MODE *a, const DEX_MODE *b) {
  return a->On == b->On &&
         (!a->On || (a->Timing == b->Timing && a->Color == b->Color));
}

static struct {
  bool Duplicate;   /* else the monitor alone */
  bool Routed;      /* a path to the monitor is committed */
  bool Stop;        /* Windows does not flip */
  DEX_GROUP Group;
  uint64_t Sequence;
  uint64_t Of[BUFFERS]; /* flip that uses the buffer, 0 = Windows writes */
  DEX_PICTURE Slot;
  bool SlotNew;
  uint32_t PanelReads; /* buffer, BUFFERS = none */
  uint64_t PanelNext, PanelDue; /* flip that the next tick shows */
  uint64_t PanelTold;  /* when it last went on */
  uint64_t Reports, MaxGap;
  uint64_t FirstOutstanding; /* the oldest flip waits since then */
  bool Present;
  uint32_t Arrivals, Departures;
  DEX_MODE Mode;
  DCP_TIMING Timing;
  uint32_t CommitId;
  uint64_t CommitBy;
  DEX_MODE Before;
  uint32_t Commits, Refused, Expired, Released, Shown;
  bool PortHeld;
  uint32_t PortEpoch, PortFrees;
  uint64_t Ghost[9]; /* the scan-out may go on after the coprocessor stops */
  uint32_t Ghosts;
  bool AutoCommit;
} W;

/* What the platform does wrong. */
static struct {
  uint32_t StuckFor;  /* so many invalidations end without a confirmation */
  uint32_t ResetsBad; /* so many resets are ignored */
  bool HaltIgnored;
} P;

static bool PlatformStuck(void) {
  if (P.StuckFor == 0)
    return StuckFault();
  P.StuckFor--;
  return true;
}
static bool PlatformIgnores(void) {
  if (P.ResetsBad == 0)
    return ResetFault();
  P.ResetsBad--;
  return true;
}
static uint32_t Starts;
/* Halted: it answers nothing, but its display engine may go on. */
static void Halted(void) {
  if (P.HaltIgnored)
    return;
  W.Ghosts = 0;
  if (M.Scanout != 0)
    W.Ghost[W.Ghosts++] = M.Scanout;
  for (uint32_t i = 0; i < M.SwapCount; i++)
    W.Ghost[W.Ghosts++] = M.Swap[i].Address;
  Running = false;
}
static void CountedRun(void) {
  Starts++;
  ModelRun();
}
static void GhostReset(void) {
  if (Running)
    W.Ghosts = 0; /* else they are known since it was halted */
  if (M.Scanout != 0)
    W.Ghost[W.Ghosts++] = M.Scanout;
  for (uint32_t i = 0; i < M.SwapCount; i++)
    W.Ghost[W.Ghosts++] = M.Swap[i].Address;
  PowerCycleWithMail();
}

/* ---- who reads what -------------------------------------------------------- */

static void CheckOne(uint64_t address) {
  uint64_t physical;
  bool text;

  if (address == 0)
    return;
  CHECK(Walk(1, 0, address, &physical, &text) || Damaged());
  /* Not confirmed: the DART may still know the way to the picture. */
  if (Backend.Range.Shown)
    physical = PICTURES + (address - Backend.Range.Address);
  if (physical < PICTURES || physical >= PICTURES + BUFFERS * PICTURE_SIZE)
    return; /* the black page */
  CHECK(WalkNoWrite);
  if (W.Expired == 0)
    CHECK(W.Of[(physical - PICTURES) / PICTURE_SIZE] != 0);
}

static void CheckReads(void) {
  if (W.PanelReads != BUFFERS)
    CHECK(W.Of[W.PanelReads] != 0);
  if (Damaged())
    return; /* the model itself may be off its rails */
  if (Running) {
    CheckOne(M.Scanout);
    for (uint32_t i = 0; i < M.SwapCount; i++)
      CheckOne(M.Swap[i].Address);
  }
  if (Running && M.SwapsDone != 0)
    W.Ghosts = 0; /* the first swap after the start, also a black one */
  for (uint32_t i = 0; i < W.Ghosts; i++)
    CheckOne(W.Ghost[i]);
}

/* ---- Windows ---------------------------------------------------------------- */

static void Told(const DEX_FLIP *flip) {
  if (flip == NULL)
    return;
  for (uint32_t i = 0; i < BUFFERS; i++)
    if (W.Of[i] != 0 && W.Of[i] < flip->Sequence)
      W.Of[i] = 0; /* Windows draws there now */
  CheckReads();
}

static uint32_t Outstanding(void) {
  uint32_t n = 0;

  for (uint32_t i = 0; i < BUFFERS; i++)
    n += W.Of[i] > W.Group.Reported[W.Duplicate ? PANEL : SCREEN];
  return n;
}

static void Reports(void) {
  const DEX_FLIP *f;

  DexGroupIdle(&W.Group);
  f = DexGroupReport(&W.Group, SCREEN);
  Told(f);
  if (!W.Duplicate && f != NULL)
    W.Reports++;
  f = DexGroupReport(&W.Group, PANEL);
  if (W.Duplicate && f != NULL) {
    W.Reports++;
    W.PanelTold = Clock;
    W.FirstOutstanding = Outstanding() ? Clock : 0;
  }
  Told(f);
}

static void Flip(void) {
  uint32_t i, best = BUFFERS;

  if (W.Stop || Outstanding() >= 2)
    return;
  for (i = 0; i < BUFFERS; i++)
    if (W.Of[i] == 0)
      best = i;
  if (best == BUFFERS)
    return;
  if (Outstanding() == 0)
    W.FirstOutstanding = Clock;
  W.Of[best] = ++W.Sequence;
  DexGroupFlip(&W.Group, W.Sequence, PICTURES + best * PICTURE_SIZE,
               &(DEX_PLANES){1, {{W.Sequence, 0}}});
  if (W.Duplicate)
    W.PanelNext = W.Sequence;
  if (W.Routed) {
    memset(&W.Slot, 0, sizeof(W.Slot));
    W.Slot.Sequence = W.Sequence;
    W.Slot.Offset = best * PICTURE_SIZE;
    W.Slot.Format = DCP_FORMAT_BGRA8;
    W.Slot.Width = W.Timing.H.Active;
    W.Slot.Height = W.Timing.V.Active;
    W.Slot.Stride = DexStride(W.Slot.Width);
    W.Slot.Source = (DCP_RECT){0, 0, W.Slot.Width, W.Slot.Height};
    W.Slot.Target = W.Slot.Source;
    W.SlotNew = true;
  }
}

static void PanelTick(void) {
  W.PanelDue = Clock + PANEL_PERIOD;
  if (!W.Duplicate || W.PanelNext == 0)
    return;
  for (uint32_t i = 0; i < BUFFERS; i++)
    if (W.Of[i] == W.PanelNext)
      W.PanelReads = i;
  (void)DexGroupShown(&W.Group, PANEL, W.PanelNext, Clock);
}

/* A new route: the pictures of the old one mean nothing any more. */
static void Route(bool routed, bool duplicate) {
  uint32_t members = (routed ? 1u << SCREEN : 0) | (duplicate ? 1u << PANEL : 0);

  W.Routed = routed;
  W.Duplicate = duplicate;
  DexGroupInit(&W.Group, members, 0);
  W.Group.Done.Sequence = W.Sequence;
  for (uint32_t t = 0; t < 2; t++) {
    W.Group.Shown[t].Sequence = W.Sequence;
    W.Group.Reported[t] = W.Sequence;
  }
  W.SlotNew = false;
  W.FirstOutstanding = 0;
  if (!duplicate)
    W.PanelReads = BUFFERS;
  W.PanelNext = 0;
  for (uint32_t i = 0; i < BUFFERS; i++)
    if (i != W.PanelReads)
      W.Of[i] = 0; /* also the one that the monitor showed */
  CheckReads();
}

static void Commit(bool on) {
  DEX_MODE off = {0};

  if (on)
    CHECK(W.Present && W.Mode.On);
  W.CommitBy = Clock + COMMIT_LIMIT;
  W.Before = Pipe.Want;
  DexPipeCommit(&Pipe, ++W.CommitId, on ? &W.Mode : &off);
}
/* The caller has left: the old mode comes back. */
static void Restore(void) {
  W.CommitBy = 0;
  DexPipeCommit(&Pipe, ++W.CommitId, &W.Before);
}

/* ---- what the pipe asks for -------------------------------------------------- */

static uint64_t OpNow(void *c) {
  (void)c;
  return Clock;
}
static bool OpAcquire(void *c, uint32_t epoch) {
  (void)c;
  PASSIVE();
  CHECK(!W.PortHeld);
  if (epoch != W.PortEpoch)
    return false;
  W.PortHeld = true;
  return true;
}
static void OpRelease(void *c, uint32_t epoch) {
  (void)c;
  PASSIVE();
  CHECK(W.PortHeld && epoch == W.PortEpoch);
  W.PortHeld = false;
  W.PortFrees++;
}
static bool OpMapRange(void *c) {
  (void)c;
  PASSIVE();
  return DcpBackendMapRange(&Backend, PICTURES, BUFFERS * PICTURE_SIZE) ==
         DcpOk;
}
static bool OpHide(void *c) {
  (void)c;
  PASSIVE();
  return DcpBackendHideRange(&Backend) == DcpOk;
}
static bool OpShow(void *c, uint64_t *address) {
  (void)c;
  PASSIVE();
  /* Nothing old may come back to the screen. */
  CHECK(M.Scanout == 0 && M.SwapCount == 0);
  *address = Backend.Range.Address;
  return DcpBackendShowRange(&Backend) == DcpOk;
}
static void OpMonitor(void *c, bool present) {
  static uint32_t index[DCP_MAX_TIMINGS];
  DCP_MODE_LIST list;
  const DCP_COLOR *color;

  (void)c;
  PASSIVE();
  CHECK(present || W.Present);
  if (present != W.Present) {
    W.Arrivals += present;
    W.Departures += !present;
  }
  W.Present = present;
  if (!present)
    return;
  DcpBuildModeList(Core.Timings, Core.TimingCount, &Core.Row->Modes, index,
                   &list);
  CHECK(list.Count != 0 || F.Kind != FaultNone);
  W.Mode.On = list.Count != 0;
  if (!W.Mode.On)
    return;
  W.Timing = Core.Timings[index[list.Preferred]];
  color = DcpFindColor(&W.Timing, 8, DCP_EOTF_SDR);
  CHECK(color != NULL);
  W.Mode.Timing = W.Timing.Id;
  W.Mode.Color = color->Id;
}
static void OpCommitted(void *c, uint32_t id, bool done) {
  (void)c;
  PASSIVE();
  if (id != W.CommitId || W.CommitBy == 0)
    return; /* the caller has left */
  W.CommitBy = 0;
  W.Commits += done;
  W.Refused += !done;
  if (done)
    Route(Pipe.Want.On, W.Duplicate);
}
static void OpReleased(void *c, DEX_RELEASE reason) {
  (void)c;
  PASSIVE();
  W.Released++;
  if (reason == DexReleaseExpired)
    W.Expired++;
  else
    CHECK(!Backend.Range.Shown);
  DexGroupLeave(&W.Group, SCREEN);
  CHECK(DexGroupRelease(&W.Group, SCREEN, reason, Backend.Range.ReadOnly));
  Reports();
}
static void OpOpened(void *c) {
  (void)c;
  PASSIVE();
  if (W.Routed)
    DexGroupJoin(&W.Group, SCREEN);
}
static bool OpTake(void *c, DEX_PICTURE *picture) {
  (void)c;
  if (!W.SlotNew)
    return false;
  *picture = W.Slot;
  W.SlotNew = false;
  return true;
}
static void OpShown(void *c, uint64_t sequence) {
  (void)c;
  W.Shown++;
  (void)DexGroupShown(&W.Group, SCREEN, sequence, Clock);
  Reports();
}
static void OpSilence(void *c) {
  (void)c;
  DcpBackendSilence(&Backend);
}
static const DEX_PIPE_OPS PipeOps = {
    OpNow,       OpAcquire,  OpRelease, OpMapRange, OpHide, OpShow, OpMonitor,
    OpCommitted, OpReleased, OpOpened,  OpTake,     OpShown,
    OpSilence};

/* ---- time --------------------------------------------------------------------- */

static uint64_t Least(uint64_t a, uint64_t b) {
  return a == 0 || (b != 0 && b < a) ? b : a;
}

static void Play(uint64_t limit) {
  uint64_t end = Clock + limit;
  uint32_t guard = 0;

  for (;;) {
    bool busy = ModelStep();
    uint64_t next;

    CHECK(++guard < 400000);
    CheckReads();
    busy |= HostHead != HostTail;
    if (HostHead != HostTail || OldMail != 0) {
      DexPipeInterrupt(&Pipe);
      CHECK(HostHead == HostTail && OldMail == 0); /* the line is down */
    }
    if (LinkPending && !F.LinkHold) {
      LinkPending = false;
      DcpCoreLinkDone(&Core, LinkId, DcpOk);
      busy = true;
    }
    if (F.Isr) {
      Level = 1;
      next = DexPipeRun(&Pipe, false);
      Level = 0;
    } else {
      next = DexPipeRun(&Pipe, true);
    }
    if (Pipe.Passive) {
      next = DexPipeRun(&Pipe, true);
    }
    CheckReads();
    if (W.AutoCommit && W.CommitBy == 0 && W.Present != W.Routed &&
        (!W.Present || W.Mode.On)) {
      Commit(W.Present);
      busy = true;
    }
    if (W.CommitBy != 0 && Clock >= W.CommitBy) {
      W.Refused++;
      Restore();
      busy = true;
    }
    if (Clock >= W.PanelDue)
      PanelTick();
    Reports();
    Flip();
    if (DexGroupLate(&W.Group, 1u << SCREEN, Clock, LATE_PERIODS * 16667)) {
      if (!Pipe.Late)
        busy = true;
      DexPipeLate(&Pipe);
    }
    if (W.Duplicate && W.FirstOutstanding != 0 &&
        Clock - W.FirstOutstanding > W.MaxGap)
      W.MaxGap = Clock - W.FirstOutstanding;
    if (busy || (W.SlotNew && Pipe.Open) || (next != 0 && next <= Clock) ||
        (Running && !M.Dead && ModelHead != ModelTail))
      continue;
    if (Clock >= end)
      return;
    next = Least(next, W.PanelDue);
    next = Least(next, W.CommitBy);
    if (SwapReady() && Running && !M.Dead)
      next = Least(next, M.Swap[0].Due);
    if (M.LateDue != 0 && Running && !M.Dead)
      next = Least(next, M.LateDue);
    if (M.Deep == 3)
      next = Least(next, M.DeepDue);
    next = Least(next, end);
    Clock = next > Clock ? next : Clock + 1;
  }
}

static void NewWorld(bool duplicate) {
  if (Allocated() == 0)
    NextPhysical = 0x810000000ull;
  NewMachine(&Core);
  CHECK(NextPhysical < 0x870000000ull); /* other things lie there */
  FakeStuck = PlatformStuck;
  FakeIgnoreReset = PlatformIgnores;
  FakeReset = GhostReset;
  FakeRun = CountedRun;
  FakeHalt = Halted;
  Starts = 0;
  memset(&F, 0, sizeof(F));
  memset(&P, 0, sizeof(P));
  memset(&W, 0, sizeof(W));
  LinkPending = false;
  W.PanelReads = BUFFERS;
  W.PanelDue = Clock + 1;
  W.AutoCommit = true;
  DexPipeInit(&Pipe, &PipeOps, NULL, &Core, 1, 0x1e);
  Route(false, duplicate);
  DexPipeStart(&Pipe);
}

static void Offer(void) {
  DexPipePort(&Pipe, ++W.PortEpoch, 2);
  W.PortHeld = false;
}

/* Ends everything: no memory is left if nothing went wrong for good. */
static void EndWorld(void) {
  bool dead = !DexPipeStop(&Pipe);

  CHECK(!W.PortHeld);
  Play(100 * MS);
  if (dead)
    return;
  CHECK(Core.State == DcpCoreOff);
  F.Kind = FaultNone; /* the rest is the test's own */
  if (Backend.Touched)
    CHECK(DcpBackendOps.Reset(&Backend) == DcpOk);
  CHECK(DcpBackendFree(&Backend) == DcpOk && Allocated() == 0);
}

/* ---- stories -------------------------------------------------------------------- */

static void Nothing(void) {
  Where = "no monitor";
  NewWorld(true);
  Play(3000 * MS);
  /* One reset: a pipe that cannot be stopped is known before a port comes.  It
   * pulses again after it had to map a part of the image. */
  CHECK(Hw.Resets == (Backend.Added != 0 ? 2u : 1u) && Backend.Step == DcpResetDone && !Running);
  CHECK(DexPipeStage(&Pipe) == DexStageNone && Pipe.Counts.Restarts == 0);
  CHECK(W.Reports > 170 && W.MaxGap <= 2 * PANEL_PERIOD);
  EndWorld();
}

static void Ordinary(bool duplicate, bool isr) {
  uint64_t before;
  uint32_t shown;

  Where = duplicate ? "duplicate" : "extend";
  NewWorld(duplicate);
  F.Isr = isr;
  Offer();
  Play(500 * MS);
  CHECK(W.PortHeld && Running && !W.Present);
  CHECK(DexPipeStage(&Pipe) == DexStageHeld);
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(6000 * MS);
  CHECK(W.Present && W.Commits == 1 && Pipe.Open);
  CHECK(DexPipeStage(&Pipe) == DexStageOpen);
  before = W.Reports;
  shown = W.Shown;
  Play(1000 * MS);
  CHECK(W.Reports - before >= 45 && W.Shown - shown >= 45);
  CHECK(Core.Edid != NULL && Core.EdidSize == EdidSize);
  if (duplicate) /* the mode set does not stop the panel either */
    CHECK(W.MaxGap <= PANEL_BOUND);

  /* Hidden and back: black, but the flips go on. */
  DexPipeVisible(&Pipe, false);
  Play(100 * MS);
  CHECK(M.Scanout == 0);
  before = W.Reports;
  Play(500 * MS);
  CHECK(W.Reports - before >= 20 && M.Scanout == 0);
  W.Stop = true;
  Play(100 * MS);
  DexPipeVisible(&Pipe, true);
  Play(100 * MS);
  CHECK(M.Scanout != 0); /* the last picture, without a new flip */
  W.Stop = false;

  /* Unplugged: Windows takes the path away later. */
  W.AutoCommit = false;
  DexPipePlug(&Pipe, W.PortEpoch, false);
  Play(100 * MS);
  CHECK(!W.Present && W.PortHeld && W.Released >= 1);
  before = W.Reports;
  Play(500 * MS);
  CHECK(W.Reports - before >= 20);
  W.AutoCommit = true;
  Play(1000 * MS);
  CHECK(!W.Routed && !Core.Powered);
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(6000 * MS);
  CHECK(W.Present && W.Routed && Pipe.Open && W.Arrivals == 2);

  /* The cable: the port is free in time. */
  before = Clock;
  DexPipeGoing(&Pipe, W.PortEpoch, Clock + 200 * MS);
  Play(200 * MS);
  CHECK(!W.PortHeld && W.PortFrees == 1 && !W.Present);
  Offer();
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(6000 * MS);
  CHECK(W.Present && Pipe.Open);

  /* The same with a coprocessor that does not answer. */
  M.Dead = true;
  DexPipeGoing(&Pipe, W.PortEpoch, Clock + 200 * MS);
  Play(200 * MS);
  CHECK(!W.PortHeld && W.PortFrees == 2 && !W.Present);
  Offer();
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(9000 * MS);
  CHECK(W.Present && Pipe.Open);
  CHECK(Pipe.Counts.Restarts == 1);
  if (duplicate)
    CHECK(W.MaxGap <= PANEL_BOUND);
  CHECK(W.Expired == 0);
  EndWorld();
}

/* The monitor's own power, off and on. */
static void Asleep(void) {
  Where = "asleep";
  NewWorld(false);
  Offer();
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(6000 * MS);
  CHECK(W.Present && Pipe.Open);
  for (uint32_t i = 0; i < 6; i++) {
    const uint64_t before = W.Reports;

    DexPipeAsleep(&Pipe, true);
    Play(1000 * MS);
    CHECK(!Core.Powered && M.Scanout == 0 && Pipe.Hidden && W.Present);
    CHECK(Pipe.Want.On && W.Reports - before >= 45);
    if (i % 2 == 1) { /* a mode is still tried, and it is dark again */
      const uint32_t aborted = Pipe.Counts.Aborted;

      Commit(true);
      Play(2000 * MS);
      CHECK(W.CommitBy == 0 && Pipe.Counts.Aborted == aborted);
      CHECK(!Core.Powered && Pipe.Hidden);
    }
    DexPipeAsleep(&Pipe, false);
    Play(2000 * MS);
    CHECK(Core.Powered && Pipe.Open && M.Scanout != 0);
  }
  /* Without a new flip nothing is shown: the memory of the last picture may be
   * somebody else's by now. */
  W.Stop = true;
  Play(200 * MS);
  CHECK(M.Scanout != 0);
  DexPipeAsleep(&Pipe, true);
  Play(500 * MS);
  DexPipeAsleep(&Pipe, false);
  Play(2000 * MS);
  CHECK(Core.Powered && Pipe.Open && M.Scanout == 0);
  W.Stop = false;
  Play(500 * MS);
  CHECK(M.Scanout != 0);
  CHECK(Pipe.Counts.Restarts == 0 && W.Arrivals == 1);
  EndWorld();
}

/* A monitor pipe that stops answering while both screens show one source. */
static void DeadMonitor(void) {
  uint32_t places = 0;

  for (uint32_t stuck = 0; stuck < 4; stuck++)
    for (uint32_t resets = 0; resets < 3; resets++)
      for (uint32_t at = 0; at < 24; at++) {
        char where[80];
        uint64_t before;
        bool isr = at & 1;
        /* Tried in this order: hide, reset (which hides nothing but has to
         * confirm its own tables), hide again. */
        bool expired = stuck == 3 || (stuck == 2 && resets != 0);
        bool dead = expired || stuck == 2 || resets != 0;

        snprintf(where, sizeof(where), "dead monitor: %u stuck, %u resets, %u",
                 stuck, resets, at);
        Where = where;
        NewWorld(true);
        F.Isr = isr;
        Offer();
        DexPipePlug(&Pipe, W.PortEpoch, true);
        Play(9000 * MS);
        CHECK(Pipe.Open && W.Routed);
        Play(at * 1500);
        W.MaxGap = 0;
        if (at % 3 == 0)
          M.Dead = true; /* silent */
        else
          M.NoSwaps = true; /* it talks, but shows nothing new */
        P.HaltIgnored = at % 4 == 3;
        P.StuckFor = stuck == 3 ? UINT32_MAX : stuck;
        P.ResetsBad = resets == 2 ? UINT32_MAX : resets;
        before = W.Reports;
        Play(2000 * MS);
        /* The panel goes on in every case, and within the bound. */
        CHECK(W.MaxGap <= PANEL_BOUND);
        CHECK(W.Reports - before >= 100);
        /* Only without any proof the picture is given up. */
        CHECK((W.Expired != 0) == expired);
        if (dead) {
          CHECK(Pipe.Dead && !W.Present && !W.PortHeld);
          /* It may still run, but nobody touches it again. */
          before = Hw.Resets + Starts;
          Offer();
          DexPipePlug(&Pipe, W.PortEpoch, true);
          Play(5000 * MS);
          CHECK(Hw.Resets + Starts == before);
          /* What the pipe may still use is not given back. */
          CHECK(!DexPipeStop(&Pipe));
        } else {
          Play(9000 * MS);
          CHECK(W.Present && Pipe.Open && W.Expired == 0);
          EndWorld();
        }
        places++;
      }
  printf("dead monitor: %u cases\n", places);
}

/* More messages at once than the core can keep. */
static void PipeFlood(void) {
  uint32_t starts;

  Where = "flood";
  for (uint32_t i = 0; i < 2; i++) {
    NewWorld(true);
    F.Isr = i;
    Offer();
    DexPipePlug(&Pipe, W.PortEpoch, true);
    Play(9000 * MS);
    CHECK(Pipe.Open);
    starts = Starts;
    for (uint32_t n = 0; n < 1000; n++)
      Say(1, 0);
    Play(9000 * MS);
    CHECK(Pipe.Counts.Floods == 1 && Starts == starts + 1);
    CHECK(W.Present && Pipe.Open && W.Expired == 0);
    CHECK(W.MaxGap <= PANEL_BOUND);
    EndWorld();
  }
}

/* A monitor whose link never comes up: the tries end, a new plug begins anew. */
static void NoLink(void) {
  uint32_t starts;

  Where = "no link";
  NewWorld(true);
  F.LinkLate = true;
  F.LinkHold = true;
  Offer();
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(120000 * MS);
  CHECK(!W.Present && Starts >= 2 && Starts <= 3);
  starts = Starts;
  Play(120000 * MS);
  CHECK(Starts == starts && Pipe.NoMonitor && W.MaxGap <= PANEL_BOUND);
  F.LinkHold = false;
  DexPipePlug(&Pipe, W.PortEpoch, false);
  Play(100 * MS);
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(9000 * MS);
  CHECK(W.Present && Pipe.Open);
  EndWorld();
}

/* A mode that fails, and a caller that does not wait to the end. */
static void Commits(void) {
  DEX_MODE good, bad;
  uint32_t done, starts;

  Where = "commits";
  NewWorld(true);
  Offer();
  DexPipePlug(&Pipe, W.PortEpoch, true);
  Play(9000 * MS);
  CHECK(Pipe.Open);
  W.AutoCommit = false;
  good = W.Mode;
  done = W.Commits;
  bad = good;
  bad.Timing = 9999;
  W.Mode = bad;
  Commit(true);
  Play(3000 * MS);
  CHECK(W.Commits == done && W.Refused == 1);
  CHECK(Same(&Pipe.Want, &good) && Pipe.Open); /* the old one is back */
  CHECK(W.MaxGap <= PANEL_BOUND);

  /* Another colour mode of the same timing, given up at every moment. */
  for (uint32_t i = 0; i < W.Timing.ColorCount; i++)
    if (W.Timing.Colors[i].Id != good.Color)
      bad = (DEX_MODE){true, good.Timing, W.Timing.Colors[i].Id};
  CHECK(!Same(&good, &bad));
  for (uint32_t at = 0; at < 60; at++) {
    W.Mode = bad;
    Commit(true);
    W.CommitBy = Clock + at * 300;
    Play(3000 * MS);
    CHECK(Pipe.Open && Pipe.Known && Same(&Pipe.Have, &Pipe.Want));
    CHECK(Same(&Pipe.Want, W.Commits == done ? &good : &bad));
    done = W.Commits;
    W.Mode = good;
    Commit(true);
    Play(3000 * MS);
    CHECK(W.Commits == done + 1 && Same(&Pipe.Have, &good) && Pipe.Open);
    done = W.Commits;
  }
  /* Done, but the caller had left a moment before it heard of it. */
  W.Mode = bad;
  Commit(true);
  Play(1000 * MS);
  CHECK(Same(&Pipe.Have, &bad));
  Restore();
  Play(3000 * MS);
  CHECK(Same(&Pipe.Have, &good) && Pipe.Open);
  /* The mode that Windows believes in is no longer possible, and nobody waits
   * for an answer: the monitor goes and comes back, once. */
  done = W.Arrivals;
  starts = Starts;
  CHECK(W.Departures + 1 == W.Arrivals);
  Pipe.Want.Timing = 9999;
  Pipe.Known = false;
  Pipe.Work = true;
  Play(9000 * MS);
  CHECK(W.Present && W.Arrivals == done + 1 && W.Departures == done);
  CHECK(!Pipe.Open && !Pipe.Want.On && Starts == starts);
  Commit(true); /* Windows chooses again */
  Play(3000 * MS);
  CHECK(Same(&Pipe.Have, &good) && Pipe.Open);
  CHECK(W.MaxGap <= PANEL_BOUND && W.Expired == 0);
  EndWorld();
}

/* Every fault of the coprocessor model at every place of a life. */
static void Faults(FAULT kind, const char *name, uint32_t step) {
  uint32_t n, restarts = 0;
  char where[80];

  for (n = 1;; n += step) {
    snprintf(where, sizeof(where), "%s %u", name, n);
    Where = where;
    NewWorld(n % 4 != 3);
    F.Kind = kind;
    F.At = n;
    F.Isr = n & 1;
    F.LinkLate = n & 2;
    F.SendRefusals = n % 5 == 0 ? 3 : 0;
    Offer();
    DexPipePlug(&Pipe, W.PortEpoch, true);
    Play(20000 * MS);
    DexPipePlug(&Pipe, W.PortEpoch, false);
    Play(3000 * MS);
    DexPipePlug(&Pipe, W.PortEpoch, true);
    Play(12000 * MS);
    if (!Pipe.Open)
      Play(12000 * MS); /* it came at the very end */
    if (W.Expired == 0 && !Pipe.Dead)
      CHECK(W.Present && Pipe.Open); /* one fault never costs the monitor */
    if (W.Duplicate)
      CHECK(W.MaxGap <= PANEL_BOUND);
    CHECK(W.Expired == 0);
    restarts += Pipe.Counts.Restarts;
    CHECK(Pipe.Counts.Restarts <= 3);
    if (Pipe.Dead) {
      CHECK(kind == FaultReset || kind == FaultUnmap);
      CHECK(!DexPipeStop(&Pipe));
    } else {
      EndWorld();
    }
    if (!F.Hit)
      break;
  }
  printf("%s: %u places, step %u, %u restarts\n", name, n - 1, step, restarts);
}

/* Plugs, cables, commits and hidden screens in any order. */
static void Randomly(uint32_t runs) {
  uint32_t open = 0;

  for (uint32_t run = 0; run < runs; run++) {
    char where[40];

    snprintf(where, sizeof(where), "random %u", run);
    Where = where;
    srand(run + 1);
    NewWorld(rand() % 4 != 0);
    F.Isr = rand() % 2;
    F.LinkLate = rand() % 2;
    for (uint32_t step = 0; step < 40; step++) {
      switch (rand() % 10) {
      case 0:
        if (!Pipe.PortOffered)
          Offer();
        break;
      case 1:
      case 2:
        DexPipePlug(&Pipe, W.PortEpoch, rand() % 3 != 0);
        break;
      case 3:
        if (rand() % 3 == 0 && Pipe.PortOffered) {
          uint64_t by = Clock + 200 * MS;

          DexPipeGoing(&Pipe, W.PortEpoch, by);
          Play(200 * MS);
          CHECK(!W.PortHeld);
        }
        break;
      case 4:
        DexPipeVisible(&Pipe, rand() % 2);
        break;
      case 5:
        if (W.CommitBy == 0 && W.Present && W.Mode.On)
          Commit(rand() % 4 != 0);
        break;
      case 6:
        W.Stop = rand() % 3 == 0;
        break;
      case 7:
        if (rand() % 6 == 0)
          M.Dead = true;
        break;
      case 8:
        DexPipeAsleep(&Pipe, rand() % 2);
        break;
      default:
        break;
      }
      Play((uint64_t)rand() % (rand() % 4 == 0 ? 4000 * MS : 40 * MS));
    }
    if (W.Duplicate)
      CHECK(W.MaxGap <= PANEL_BOUND);
    CHECK(W.Expired == 0 && !Pipe.Dead);
    /* And it always comes back. */
    W.Stop = false;
    DexPipeVisible(&Pipe, true);
    DexPipeAsleep(&Pipe, false);
    Offer();
    DexPipePlug(&Pipe, W.PortEpoch, true);
    Play(15000 * MS);
    CHECK(W.Present && Pipe.Open && M.Scanout != 0);
    open++;
    EndWorld();
  }
  printf("random: %u lives\n", open);
}

int main(int argc, char **argv) {
  if (argc != 6)
    return 2;
  Timings = Load(argv[1], &TimingsSize);
  Attributes = Load(argv[2], &AttributesSize);
  EdidData = Load(argv[3], &EdidSize);
  LinkService = Load(argv[4], &LinkSize);
  AvService = Load(argv[5], &AvSize);
  Nothing();
  Ordinary(true, false);
  Ordinary(true, true);
  Ordinary(false, true);
  Asleep();
  DeadMonitor();
  PipeFlood();
  NoLink();
  Commits();
  Faults(FaultAllocate, "allocate", 1);
  Faults(FaultUnmap, "unmap", 1);
  Faults(FaultReset, "reset", 1);
  Faults(FaultLink, "link", 1);
  Faults(FaultRefuseStart, "refused start", 7);
  Faults(FaultRefuseSubmit, "refused swap", 7);
  Faults(FaultAbort, "swap given up", 7);
  Faults(FaultDrop, "silence", 13);
  Faults(FaultLose, "lost message", 13);
  Faults(FaultCrash, "crash", 13);
  Faults(FaultGarbage, "damaged message", 13);
  Faults(FaultRing, "damaged memory", 13);
  Randomly(300);
  printf("OK\n");
  return 0;
}
