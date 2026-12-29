/* SPDX-License-Identifier: MIT */
#include "display_ext_route.h"

/* ---- paths ---------------------------------------------------------------- */

void DexRoutesInit(DEX_ROUTES *routes, uint32_t targets) {
  uint32_t i;

  routes->Targets = targets < DEX_MAX_TARGETS ? targets : DEX_MAX_TARGETS;
  for (i = 0; i < DEX_MAX_TARGETS; i++)
    routes->Source[i] = DEX_NO_SOURCE;
}

uint32_t DexTargetsOf(const DEX_ROUTES *routes, uint32_t source) {
  uint32_t i, bits = 0;

  for (i = 0; i < routes->Targets; i++)
    if (source != DEX_NO_SOURCE && routes->Source[i] == source)
      bits |= 1u << i;
  return bits;
}

static bool OneBit(uint32_t bits) { return (bits & (bits - 1u)) == 0; }

bool DexRoutesAdd(DEX_ROUTES *routes, uint32_t source, uint32_t target,
                  uint32_t sources, uint32_t sharing) {
  uint32_t all;

  if (source >= sources || target >= routes->Targets ||
      routes->Source[target] != DEX_NO_SOURCE)
    return false;
  all = DexTargetsOf(routes, source) | 1u << target;
  /* One of them may be unable to share: only the others can get lost. */
  if (!OneBit(all) && !OneBit(all & ~sharing))
    return false;
  routes->Source[target] = source;
  return true;
}

/* ---- sizes ---------------------------------------------------------------- */

static bool ScaleOk(uint32_t source, uint32_t target,
                    const DCP_PIPE_LIMITS *limits) {
  return target >= limits->MinTarget &&
         (uint64_t)target <= (uint64_t)source * limits->MaxUp &&
         (uint64_t)source <= (uint64_t)target * limits->MaxDown;
}

bool DexFit(DEX_SIZE source, DEX_SIZE screen, DEX_SCALING scaling,
            const DCP_PIPE_LIMITS *limits, DCP_RECT *target) {
  uint32_t width = screen.Width, height = screen.Height;

  if (source.Width == 0 || source.Height == 0 || width == 0 || height == 0)
    return false;
  switch (scaling) {
  case DexScalingIdentity:
    if (source.Width != width || source.Height != height)
      return false;
    break;
  case DexScalingCentered:
    if (source.Width > width || source.Height > height)
      return false;
    width = source.Width;
    height = source.Height;
    break;
  case DexScalingStretched:
    break;
  case DexScalingAspect:
    /* The direction that is relatively longer fills the screen. */
    if ((uint64_t)source.Width * height >= (uint64_t)source.Height * width)
      height = (uint32_t)((uint64_t)source.Height * width / source.Width);
    else
      width = (uint32_t)((uint64_t)source.Width * height / source.Height);
    break;
  default:
    return false;
  }
  if (!ScaleOk(source.Width, width, limits) ||
      !ScaleOk(source.Height, height, limits))
    return false;
  target->X = (screen.Width - width) / 2u;
  target->Y = (screen.Height - height) / 2u;
  target->Width = width;
  target->Height = height;
  return true;
}

uint32_t DexScalings(DEX_SIZE source, DEX_SIZE screen,
                     const DCP_PIPE_LIMITS *limits) {
  DCP_RECT unused;
  uint32_t bits = 0;
  int i;

  if (source.Width == screen.Width && source.Height == screen.Height)
    return DexFit(source, screen, DexScalingIdentity, limits, &unused)
               ? 1u << DexScalingIdentity
               : 0;
  for (i = DexScalingCentered; i < DexScalingCount; i++)
    if (DexFit(source, screen, (DEX_SCALING)i, limits, &unused))
      bits |= 1u << i;
  return bits;
}

/* The scan-out wants multiples of 64 bytes. */
uint32_t DexStride(uint32_t width) {
  return width > 0x3ffffff0u ? 0 : (width * 4u + 63u) & ~63u;
}

uint32_t DexSourceSizes(const DCP_TIMING *timings, const uint32_t *index,
                        const DCP_MODE_LIST *list, const DEX_SIZE *screen,
                        const DCP_PIPE_LIMITS *limits, DEX_SIZE *sizes,
                        uint32_t capacity) {
  uint32_t i, j, count = 0;

  for (i = 0; i < list->Count && count < capacity; i++) {
    const DCP_TIMING *t = &timings[index[i]];
    DEX_SIZE size = {t->H.Active, t->V.Active};

    for (j = 0; j < count; j++)
      if (sizes[j].Width == size.Width && sizes[j].Height == size.Height)
        break;
    if (j < count)
      continue;
    if (DexScalings(size, screen != NULL ? *screen : size, limits) != 0)
      sizes[count++] = size;
  }
  return count;
}

const DCP_TIMING *DexFindTiming(const DCP_TIMING *timings,
                                const uint32_t *index,
                                const DCP_MODE_LIST *list, DEX_SIZE size,
                                uint64_t numerator, uint64_t denominator) {
  const DCP_TIMING *best = NULL;
  uint64_t least = 0;
  uint64_t rate;
  uint32_t i;

  if (denominator == 0 || numerator > UINT64_MAX >> 16)
    return NULL;
  rate = (numerator << 16) / denominator;
  for (i = 0; i < list->Count; i++) {
    const DCP_TIMING *t = &timings[index[i]];
    uint64_t gap = t->Rate > rate ? t->Rate - rate : rate - t->Rate;

    if (t->H.Active != size.Width || t->V.Active != size.Height)
      continue;
    /* Windows hands back our own fraction: only rounding may differ. */
    if (gap <= 4 && (best == NULL || gap < least)) {
      best = t;
      least = gap;
    }
  }
  return best;
}

/* ---- pictures ------------------------------------------------------------- */

static DEX_FLIP *Slot(DEX_GROUP *group, uint64_t sequence) {
  return &group->Flips[sequence & (DEX_FLIPS - 1u)];
}

void DexGroupInit(DEX_GROUP *group, uint32_t members, uint64_t address) {
  static const DEX_GROUP empty = {0};

  *group = empty;
  group->Members = members;
  group->Done.Address = address;
}

void DexGroupFlip(DEX_GROUP *group, uint64_t sequence, uint64_t address,
                  const DEX_PLANES *planes) {
  DEX_FLIP *flip = Slot(group, sequence);

  group->Newest = sequence;
  flip->Sequence = sequence;
  flip->Address = address;
  flip->Planes = *planes;
}

void DexGroupCancel(DEX_GROUP *group, uint64_t sequence) {
  DEX_FLIP *flip = Slot(group, sequence);

  if (flip->Sequence == sequence)
    flip->Sequence = 0;
}

uint64_t DexGroupFindId(const DEX_GROUP *group, uint32_t layer,
                        uint64_t presentId) {
  uint64_t best = 0;
  uint32_t i, n;

  for (i = 0; i < DEX_FLIPS; i++) {
    const DEX_FLIP *f = &group->Flips[i];

    for (n = 0; n < f->Planes.Count; n++)
      if (f->Sequence > best && f->Planes.Plane[n].Layer == layer &&
          f->Planes.Plane[n].PresentId == presentId)
        best = f->Sequence;
  }
  return best;
}

uint64_t DexGroupFindAddress(const DEX_GROUP *group, uint64_t address) {
  uint64_t best = 0;
  uint32_t i;

  for (i = 0; i < DEX_FLIPS; i++) {
    const DEX_FLIP *f = &group->Flips[i];

    if (f->Sequence > best && f->Planes.Count == 0 && f->Address == address)
      best = f->Sequence;
  }
  return best;
}

/* The newest picture that nobody waits for any more. */
static bool Advance(DEX_GROUP *group) {
  const DEX_FLIP *least = NULL;
  uint32_t t;

  for (t = 0; t < DEX_MAX_TARGETS; t++)
    if (((group->Members | group->Lost) >> t & 1u) &&
        (least == NULL || group->Shown[t].Sequence < least->Sequence))
      least = &group->Shown[t];
  if (least == NULL || least->Sequence <= group->Done.Sequence)
    return false;
  group->Done = *least;
  return true;
}

bool DexGroupShown(DEX_GROUP *group, uint32_t target, uint64_t sequence,
                   uint64_t now) {
  const DEX_FLIP *flip = Slot(group, sequence);
  uint64_t newest = 0;
  uint32_t t;

  if (target >= DEX_MAX_TARGETS || sequence == 0 ||
      flip->Sequence != sequence ||
      sequence <= group->Shown[target].Sequence ||
      !((group->Members | group->Lost) >> target & 1u))
    return false;
  group->Shown[target] = *flip;
  for (t = 0; t < DEX_MAX_TARGETS; t++)
    if ((group->Members >> t & 1u) && group->Shown[t].Sequence > newest)
      newest = group->Shown[t].Sequence;
  for (t = 0; t < DEX_MAX_TARGETS; t++) {
    if (!(group->Members >> t & 1u) || group->Shown[t].Sequence >= newest)
      group->Since[t] = 0;
    else if (group->Since[t] == 0 || t == target)
      group->Since[t] = now != 0 ? now : 1; /* it moves: a new start */
  }
  return Advance(group);
}

uint32_t DexGroupLate(const DEX_GROUP *group, uint32_t candidates, uint64_t now,
                      uint64_t limit) {
  uint32_t t, late = 0;

  for (t = 0; t < DEX_MAX_TARGETS; t++)
    if ((group->Members & candidates) >> t & 1u && group->Since[t] != 0 &&
        now > group->Since[t] && now - group->Since[t] > limit)
      late |= 1u << t;
  return late;
}

void DexGroupJoin(DEX_GROUP *group, uint32_t target) {
  if (target >= DEX_MAX_TARGETS || (group->Members >> target & 1u))
    return;
  group->Members |= 1u << target;
  group->Lost &= ~(1u << target);
  group->Shown[target] = group->Done;
  group->Since[target] = 0;
}

void DexGroupLeave(DEX_GROUP *group, uint32_t target) {
  if (target < DEX_MAX_TARGETS && (group->Members >> target & 1u)) {
    group->Members &= ~(1u << target);
    group->Lost |= 1u << target;
    group->Since[target] = 0;
  }
}

bool DexGroupRelease(DEX_GROUP *group, uint32_t target, DEX_RELEASE reason,
                     bool readOnly) {
  if (target >= DEX_MAX_TARGETS || !(group->Lost >> target & 1u))
    return true;
  if (reason == DexReleaseNone || (reason == DexReleaseExpired && !readOnly))
    return false;
  group->Lost &= ~(1u << target);
  (void)Advance(group);
  return true;
}

void DexGroupIdle(DEX_GROUP *group) {
  const DEX_FLIP *newest = Slot(group, group->Newest);

  if ((group->Members | group->Lost) == 0 && group->Newest != 0 &&
      newest->Sequence == group->Newest)
    group->Done = *newest;
}

bool DexGroupReused(const DEX_GROUP *group, uint64_t address) {
  uint32_t i;

  for (i = 0; i < DEX_FLIPS; i++)
    if (group->Flips[i].Sequence > group->Done.Sequence &&
        group->Flips[i].Planes.Count == 0 && group->Flips[i].Address == address)
      return true;
  return false;
}

const DEX_FLIP *DexGroupReport(DEX_GROUP *group, uint32_t target) {
  const DEX_FLIP *done = &group->Done;

  if (target >= DEX_MAX_TARGETS || group->Reported[target] >= done->Sequence)
    return NULL;
  /* Without an identifier Windows knows a picture by its address only.  If the
   * same address was flipped to again, it would take this for the later one
   * and write to a picture between them that is still on a screen. */
  if (done->Planes.Count == 0 && DexGroupReused(group, done->Address))
    return NULL;
  group->Reported[target] = done->Sequence;
  return done;
}

/* ---- vertical sync --------------------------------------------------------- */

void DexClockStart(DEX_CLOCK *clock, uint32_t rate, uint64_t second,
                   uint64_t now) {
  clock->Period = rate == 0 ? 0 : (second << 16) / rate;
  clock->Last = now;
}

void DexClockShown(DEX_CLOCK *clock, uint64_t now) { clock->Last = now; }

uint64_t DexClockNext(const DEX_CLOCK *clock, bool expecting) {
  return clock->Period == 0 ? 0
                            : clock->Last + clock->Period +
                                  (expecting ? clock->Period / 4u : 0);
}

bool DexClockTick(DEX_CLOCK *clock, uint64_t now, bool expecting) {
  uint64_t next = DexClockNext(clock, expecting);

  if (next == 0 || now < next)
    return false;
  /* Late by several: one report, and the phase stays. */
  clock->Last += (now - clock->Last) / clock->Period * clock->Period;
  return true;
}
