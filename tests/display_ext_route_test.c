/* SPDX-License-Identifier: MIT */
/* Rules of the external display without an operating system. */
#include "display_ext_route.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x)                                                               \
  do {                                                                         \
    if (!(x)) {                                                                \
      fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x);                  \
      abort();                                                                 \
    }                                                                          \
  } while (0)

static const DCP_PIPE_LIMITS Limits = {2, 32, 4, 2};

static void Routes(void) {
  DEX_ROUTES r;

  DexRoutesInit(&r, 3);
  CHECK(DexTargetsOf(&r, 0) == 0 && DexTargetsOf(&r, DEX_NO_SOURCE) == 0);
  CHECK(DexRoutesAdd(&r, 0, 1, 3, 6)); /* second screen only */
  CHECK(!DexRoutesAdd(&r, 1, 1, 3, 6)); /* one target, two sources */
  CHECK(DexRoutesAdd(&r, 1, 0, 3, 6)); /* the panel on another source */
  CHECK(!DexRoutesAdd(&r, 3, 2, 3, 6) && !DexRoutesAdd(&r, 0, 3, 3, 6));
  CHECK(DexRoutesAdd(&r, 0, 2, 3, 6)); /* two monitors, one picture */
  CHECK(DexTargetsOf(&r, 0) == 6 && DexTargetsOf(&r, 1) == 1);

  /* The panel cannot get lost, a pipe that can only read may. */
  DexRoutesInit(&r, 3);
  CHECK(DexRoutesAdd(&r, 0, 0, 3, 2) && DexRoutesAdd(&r, 0, 1, 3, 2));
  CHECK(!DexRoutesAdd(&r, 0, 2, 3, 2)); /* this one may write */
  CHECK(DexRoutesAdd(&r, 1, 2, 3, 2)); /* alone it is fine */
  DexRoutesInit(&r, 2);
  CHECK(DexRoutesAdd(&r, 0, 1, 2, 0) && !DexRoutesAdd(&r, 0, 0, 2, 0));
  DexRoutesInit(&r, 99);
  CHECK(r.Targets == DEX_MAX_TARGETS);
}

static bool Fit(uint32_t w, uint32_t h, uint32_t sw, uint32_t sh,
                DEX_SCALING scaling, DCP_RECT want) {
  DCP_RECT got = {9, 9, 9, 9};
  bool ok = DexFit((DEX_SIZE){w, h}, (DEX_SIZE){sw, sh}, scaling, &Limits, &got);

  if (!ok)
    return want.Width == 0;
  return !memcmp(&got, &want, sizeof(got));
}

static void Sizes(void) {
  const DCP_RECT no = {0, 0, 0, 0};
  DCP_RECT r;

  CHECK(Fit(1920, 1080, 1920, 1080, DexScalingIdentity,
            (DCP_RECT){0, 0, 1920, 1080}));
  CHECK(Fit(1920, 1080, 1920, 1200, DexScalingIdentity, no));
  CHECK(Fit(1280, 720, 1920, 1200, DexScalingCentered,
            (DCP_RECT){320, 240, 1280, 720}));
  CHECK(Fit(2560, 1440, 1920, 1200, DexScalingCentered, no));
  CHECK(Fit(1280, 720, 1920, 1200, DexScalingStretched,
            (DCP_RECT){0, 0, 1920, 1200}));
  CHECK(Fit(1280, 720, 1920, 1200, DexScalingAspect,
            (DCP_RECT){0, 60, 1920, 1080}));
  CHECK(Fit(1280, 1024, 1920, 1080, DexScalingAspect,
            (DCP_RECT){285, 0, 1350, 1080}));
  CHECK(Fit(3840, 2160, 1920, 1080, DexScalingStretched,
            (DCP_RECT){0, 0, 1920, 1080}));
  CHECK(Fit(3841, 2160, 1920, 1080, DexScalingStretched, no)); /* below half */
  CHECK(Fit(479, 270, 1920, 1080, DexScalingStretched, no)); /* over 4 times */
  CHECK(Fit(0, 1080, 1920, 1080, DexScalingStretched, no));
  CHECK(Fit(1920, 1080, 0, 1080, DexScalingCentered, no));
  CHECK(Fit(1920, 1080, 1920, 1080, DexScalingCount, no));
  CHECK(DexScalings((DEX_SIZE){1920, 1080}, (DEX_SIZE){1920, 1080}, &Limits) ==
        1u << DexScalingIdentity);
  CHECK(DexScalings((DEX_SIZE){1280, 720}, (DEX_SIZE){1920, 1080}, &Limits) ==
        (1u << DexScalingCentered | 1u << DexScalingStretched |
         1u << DexScalingAspect));
  CHECK(DexScalings((DEX_SIZE){2560, 1440}, (DEX_SIZE){1920, 1080}, &Limits) ==
        (1u << DexScalingStretched | 1u << DexScalingAspect));
  CHECK(DexScalings((DEX_SIZE){300, 200}, (DEX_SIZE){1920, 1080}, &Limits) ==
        1u << DexScalingCentered);
  CHECK(DexStride(1920) == 7680 && DexStride(1366) == 5504);
  CHECK(DexStride(0x3ffffff1u) == 0);

  /* Whatever DexFit allows, the core's own check of a frame allows too. */
  for (uint32_t n = 0; n < 400000; n++) {
    DEX_SIZE s = {1 + (uint32_t)rand() % 5000, 1 + (uint32_t)rand() % 3000};
    DEX_SIZE m = {1 + (uint32_t)rand() % 5000, 1 + (uint32_t)rand() % 3000};
    DEX_SCALING how = (DEX_SCALING)(rand() % DexScalingCount);
    DCP_FRAME f = {0};

    if (n % 5 == 0)
      m = s;
    if (!DexFit(s, m, how, &Limits, &r))
      continue;
    f.Layers[0].Address = 0x4000;
    f.Layers[0].Format = DCP_FORMAT_BGRA8;
    f.Layers[0].Width = s.Width;
    f.Layers[0].Height = s.Height;
    f.Layers[0].Stride = DexStride(s.Width);
    f.Layers[0].Source = (DCP_RECT){0, 0, s.Width, s.Height};
    f.Layers[0].Target = r;
    CHECK(DcpCheckFrame(&f, &Limits, m.Width, m.Height) == DcpOk);
    CHECK(r.X + r.Width / 2u - m.Width / 2u + 1u <= 2u);
  }
}

static DCP_TIMING Timing(uint32_t id, uint32_t w, uint32_t h, uint32_t rate) {
  DCP_TIMING t;

  memset(&t, 0, sizeof(t));
  t.Id = id;
  t.H.Active = w;
  t.V.Active = h;
  t.Rate = rate;
  return t;
}

static void Lists(void) {
  const DCP_TIMING t[] = {
      Timing(1, 3440, 1440, 3930365), Timing(2, 3440, 1440, 3276800),
      Timing(3, 1920, 1080, 3932160), Timing(4, 1920, 1080, 3928228),
      Timing(5, 640, 480, 3932160),   Timing(6, 4096, 2160, 1966080)};
  const uint32_t index[] = {0, 1, 2, 3, 4}; /* the last is not offered */
  const DCP_MODE_LIST list = {.Count = 5};
  const DEX_SIZE screen = {3440, 1440}, small = {1280, 720};
  DEX_SIZE s[8];

  CHECK(DexSourceSizes(t, index, &list, NULL, &Limits, s, 8) == 3);
  CHECK(s[0].Width == 3440 && s[1].Width == 1920 && s[2].Height == 480);
  CHECK(DexSourceSizes(t, index, &list, NULL, &Limits, s, 2) == 2);
  /* 640 to 3440 is over four times, but centered it still works. */
  CHECK(DexSourceSizes(t, index, &list, &screen, &Limits, s, 8) == 3);
  /* 3440 to 1280 is under a half. */
  CHECK(DexSourceSizes(t, index, &list, &small, &Limits, s, 8) == 2);
  CHECK(s[0].Width == 1920);

  CHECK(DexFindTiming(t, index, &list, screen, 3930365, 65536) == &t[0]);
  CHECK(DexFindTiming(t, index, &list, screen, 50, 1) == &t[1]);
  CHECK(DexFindTiming(t, index, &list, (DEX_SIZE){1920, 1080}, 60000, 1001) ==
        &t[3]);
  CHECK(DexFindTiming(t, index, &list, (DEX_SIZE){1920, 1080}, 60, 1) == &t[2]);
  CHECK(DexFindTiming(t, index, &list, screen, 60, 1) == NULL);
  CHECK(DexFindTiming(t, index, &list, (DEX_SIZE){4096, 2160}, 30, 1) == NULL);
  CHECK(DexFindTiming(t, index, &list, screen, 1, 0) == NULL);
  CHECK(DexFindTiming(t, index, &list, screen, UINT64_MAX, 1) == NULL);
}

static uint64_t Counter;
static uint64_t Flip(DEX_GROUP *g, uint64_t address, uint32_t layer, bool hasId,
                     uint64_t id) {
  const DEX_PLANES planes = {hasId, {{id, layer}}};

  DexGroupFlip(g, ++Counter, address, &planes);
  return Counter;
}

static void Groups(void) {
  DEX_GROUP g;
  const DEX_FLIP *f;

  /* Two targets: the slower one decides, both are told the same. */
  DexGroupInit(&g, 3, 0x111);
  CHECK(g.Done.Address == 0x111 && DexGroupReport(&g, 0) == NULL);
  CHECK(Flip(&g, 0xa000, 0, true, 7) == 1);
  CHECK(DexGroupFindId(&g, 0, 7) == 1 && DexGroupFindId(&g, 1, 7) == 0);
  CHECK(DexGroupFindId(&g, 0, 8) == 0);
  CHECK(!DexGroupShown(&g, 0, 1, 100));
  CHECK(DexGroupReport(&g, 0) == NULL && g.Done.Address == 0x111);
  CHECK(DexGroupLate(&g, 3, 150, 50) == 0 && DexGroupLate(&g, 3, 151, 50) == 2);
  CHECK(DexGroupLate(&g, 1, 151, 50) == 0); /* only who may be lost */
  CHECK(DexGroupShown(&g, 1, 1, 160));
  CHECK(DexGroupLate(&g, 3, 9999, 50) == 0);
  f = DexGroupReport(&g, 0);
  CHECK(f != NULL && f->Planes.Plane[0].PresentId == 7 && f->Address == 0xa000);
  CHECK(DexGroupReport(&g, 0) == NULL && DexGroupReport(&g, 1) != NULL);
  CHECK(!DexGroupShown(&g, 1, 1, 170) && !DexGroupShown(&g, 1, 2, 170));
  CHECK(!DexGroupShown(&g, 2, 1, 170) && !DexGroupShown(&g, 9, 1, 170));

  /* One that is slower but moves is not late. */
  for (uint64_t n = 2; n < 40; n++) {
    CHECK(Flip(&g, n << 12, 0, true, n + 100) == n);
    (void)DexGroupShown(&g, 0, n, n * 100);
    CHECK(DexGroupLate(&g, 2, n * 100 + 50, 160) == 0);
    if (n > 2)
      CHECK(DexGroupShown(&g, 1, n - 1, n * 100 + 50));
  }

  /* Lost: its picture is held until there is a proof. */
  CHECK(DexGroupReport(&g, 0)->Sequence == 38);
  DexGroupLeave(&g, 1);
  CHECK(DexGroupLate(&g, 2, 1u << 30, 1) == 0);
  CHECK(DexGroupReport(&g, 0) == NULL);
  CHECK(!DexGroupRelease(&g, 1, DexReleaseNone, true));
  CHECK(!DexGroupRelease(&g, 1, DexReleaseExpired, false));
  CHECK(DexGroupReport(&g, 0) == NULL);
  CHECK(DexGroupShown(&g, 1, 39, 5000)); /* it was only slow */
  CHECK(DexGroupReport(&g, 0)->Sequence == 39);
  (void)Flip(&g, 0x5000, 0, true, 500);
  (void)DexGroupShown(&g, 0, 40, 5100);
  CHECK(DexGroupReport(&g, 0) == NULL); /* still held: it is lost */
  CHECK(DexGroupRelease(&g, 1, DexReleaseHidden, false));
  CHECK(DexGroupReport(&g, 0)->Sequence == 40);
  CHECK(DexGroupRelease(&g, 1, DexReleaseNone, false)); /* holds nothing */
  (void)Flip(&g, 0x6000, 0, true, 501);
  CHECK(DexGroupShown(&g, 0, 41, 5200)); /* alone now */
  DexGroupLeave(&g, 0);
  DexGroupIdle(&g); /* not while somebody may read */
  CHECK(DexGroupReport(&g, 0)->Sequence == 41);
  CHECK(DexGroupRelease(&g, 0, DexReleaseExpired, true));

  /* Nobody left: flips are done as they come. */
  (void)Flip(&g, 0x7000, 0, true, 502);
  CHECK(DexGroupReport(&g, 0) == NULL);
  DexGroupIdle(&g);
  CHECK(DexGroupReport(&g, 0)->Planes.Plane[0].PresentId == 502);

  /* Two planes: found by either, and both are told. */
  Counter = 0;
  DexGroupInit(&g, 2, 0);
  {
    const DEX_PLANES two = {2, {{7, 0}, {9, 1}}};

    DexGroupFlip(&g, ++Counter, 0xa000, &two);
  }
  CHECK(DexGroupFindId(&g, 0, 7) == 1 && DexGroupFindId(&g, 1, 9) == 1);
  CHECK(DexGroupFindId(&g, 1, 7) == 0 && DexGroupFindId(&g, 0, 9) == 0);
  CHECK(DexGroupFindAddress(&g, 0xa000) == 0); /* it has identifiers */
  CHECK(DexGroupShown(&g, 1, 1, 1));
  f = DexGroupReport(&g, 1);
  CHECK(f != NULL && f->Planes.Count == 2 && f->Planes.Plane[1].PresentId == 9 &&
        f->Planes.Plane[1].Layer == 1);

  /* The panel refused a flip: nobody shows it, the next one counts. */
  Counter = 0;
  DexGroupInit(&g, 3, 0);
  DexGroupCancel(&g, Flip(&g, 0x1000, 0, true, 1));
  CHECK(DexGroupFindId(&g, 0, 1) == 0 && DexGroupFindAddress(&g, 0x1000) == 0);
  CHECK(!DexGroupShown(&g, 0, 1, 1));
  CHECK(Flip(&g, 0x1000, 0, true, 1) == 2);
  CHECK(!DexGroupShown(&g, 0, 2, 1) && DexGroupShown(&g, 1, 2, 1));
  CHECK(DexGroupReport(&g, 1)->Planes.Plane[0].PresentId == 1);

  /* Only addresses: A, B, A.  A is not reported while B may be read. */
  Counter = 0;
  DexGroupInit(&g, 3, 0);
  (void)Flip(&g, 0xa000, 0, false, 0);
  (void)Flip(&g, 0xb000, 0, false, 0);
  (void)Flip(&g, 0xa000, 0, false, 0);
  CHECK(DexGroupFindAddress(&g, 0xa000) == 3);
  (void)DexGroupShown(&g, 0, 3, 1);
  CHECK(DexGroupShown(&g, 1, 1, 1));
  CHECK(DexGroupReport(&g, 0) == NULL && DexGroupReport(&g, 1) == NULL);
  CHECK(DexGroupReused(&g, 0xa000) && DexGroupReused(&g, 0xb000));
  CHECK(DexGroupShown(&g, 1, 2, 1)); /* B: Windows writes to A at most */
  CHECK(DexGroupReport(&g, 1)->Address == 0xb000);
  /* Told at every sync: B may be named again, an old A may not. */
  CHECK(DexGroupReused(&g, 0xa000) && !DexGroupReused(&g, 0xb000));
  CHECK(DexGroupShown(&g, 1, 3, 1) && DexGroupReport(&g, 0) != NULL);
  CHECK(!DexGroupReused(&g, 0xa000));
  (void)Flip(&g, 0xc000, 0, true, 7); /* known by its number */
  CHECK(!DexGroupReused(&g, 0xc000));
}

/*
 * Random life of a group against a plain model of who reads what.  The rule:
 * when Windows is told of flip n, no target reads a picture older than n,
 * except one that was given up after all proofs failed.
 */
static void GroupsRandomly(void) {
  for (uint32_t run = 0; run < 3000; run++) {
    uint32_t targets = 1 + (uint32_t)rand() % 4;
    uint64_t reads[DEX_MAX_TARGETS] = {0}, told[DEX_MAX_TARGETS] = {0};
    bool gone[DEX_MAX_TARGETS] = {false}, member[DEX_MAX_TARGETS];
    DEX_GROUP g;
    uint64_t next = 0;

    Counter = 0;
    memset(member, 1, sizeof(member));
    DexGroupInit(&g, (1u << targets) - 1u, 0);
    for (uint32_t step = 0; step < 400; step++) {
      uint32_t t = (uint32_t)rand() % targets;

      switch (rand() % 8) {
      case 0:
      case 1:
      case 2: {
        uint64_t oldest = next;

        for (uint32_t i = 0; i < targets; i++)
          if (!gone[i] && reads[i] < oldest)
            oldest = reads[i];
        if (next - oldest < 6) /* Windows waits for the reports */
          next = Flip(&g, next << 14 | 1u << 30, 0, true, next + 1);
        break;
      }
      case 6:
        if (rand() % 40 == 0) {
          DexGroupLeave(&g, t);
          member[t] = false;
        }
        break;
      case 7:
        if (!member[t] && rand() % 10 == 0 &&
            DexGroupRelease(&g, t, DexReleaseHidden, false))
          gone[t] = true;
        break;
      default:
        if (!gone[t] && reads[t] < next) {
          reads[t] += 1 + (uint64_t)rand() % (next - reads[t]);
          (void)DexGroupShown(&g, t, reads[t], step + 1);
        }
        break;
      }
      for (uint32_t r = 0; r < targets; r++) {
        const DEX_FLIP *f = DexGroupReport(&g, r);

        if (f == NULL)
          continue;
        CHECK(f->Sequence > told[r]);
        told[r] = f->Sequence;
        for (uint32_t i = 0; i < targets; i++)
          CHECK(gone[i] || reads[i] >= f->Sequence);
      }
    }
    /* And nothing is kept back for ever. */
    for (uint32_t i = 0; i < targets; i++) {
      if (!member[i])
        CHECK(DexGroupRelease(&g, i, DexReleaseHidden, false));
      else if (reads[i] < next)
        (void)DexGroupShown(&g, i, next, 1000);
    }
    if (g.Members != 0) {
      (void)DexGroupReport(&g, 0);
      CHECK(g.Done.Sequence == next && g.Reported[0] == next);
    }
  }
}

static void Clock(void) {
  DEX_CLOCK c;
  uint32_t ticks = 0;

  DexClockStart(&c, 60u << 16, 10000000, 1000);
  CHECK(c.Period == 166666 && DexClockNext(&c, false) == 167666);
  CHECK(!DexClockTick(&c, 167665, false) && DexClockTick(&c, 167666, false));
  CHECK(!DexClockTick(&c, 167666, false));
  /* Three periods late: one tick, same phase. */
  CHECK(DexClockTick(&c, 167666 + 3 * 166666 + 5, false));
  CHECK(c.Last == 167666 + 3 * 166666);
  CHECK(!DexClockTick(&c, 10, false)); /* a time before the last one */
  /* A picture that is due reports the sync itself. */
  DexClockShown(&c, 1000000);
  for (uint64_t frame = 1; frame <= 100; frame++) {
    uint64_t shown = 1000000 + frame * 166666 + (frame % 7) * 1000;

    ticks += DexClockTick(&c, 1000000 + frame * 166666, true);
    ticks += DexClockTick(&c, shown, true);
    DexClockShown(&c, shown);
  }
  CHECK(ticks == 0);
  CHECK(DexClockTick(&c, DexClockNext(&c, true), true));
  DexClockStart(&c, 0, 10000000, 1000);
  CHECK(DexClockNext(&c, true) == 0 && !DexClockTick(&c, 1u << 30, false));
}

int main(void) {
  srand(4);
  Routes();
  Sizes();
  Lists();
  Groups();
  GroupsRandomly();
  Clock();
  printf("OK\n");
  return 0;
}
