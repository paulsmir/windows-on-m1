/* Included by g4_layers_test.c: renders of several layers. */
#include "apple_agx_g3_private_storage.h"
#include "apple_agx_g4_layers.h"
#include "agx_win32_layered.h"

static unsigned long long get(const unsigned char *p, unsigned n) {
  unsigned long long v = 0;
  while (n--) v = v << 8 | p[n];
  return v;
}
/* Words of (object, offset) that may differ between n layers and one. */
static const unsigned may_differ[][3] = {
  {18, 0x168, 8}, {18, 0x180, 4}, {18, 0x6f0, 4}, /* metadata, tile_config x2 */
  {19, 0x98, 8}, {19, 0x3ec, 4}, {19, 0x46c, 8},  /* metadata, layers, TPC size */
  {15, 0x9c, 4}, {15, 0xac, 4}, {15, 0xbc, 4},    /* attachment lengths */
};
static void compare(const SHAPE *s) {
  static JOB n, o;
  SHAPE single = *s;
  single.layers = 1;
  describe(&n, s);
  describe(&o, &single);
  /* The builder's own copy too: the arena is what a later restart re-reads. */
  assert(build(&n) && build(&o));
  for (unsigned i = 0; i < 36; ++i) {
    if (!n.active[i].Data) continue;
    assert(n.active[i].Size == o.active[i].Size && n.active[i].GpuVa == o.active[i].GpuVa);
    for (unsigned at = 0; at < n.active[i].Size; ++at) {
      unsigned known = 0;
      if (n.active[i].Data[at] == o.active[i].Data[at]) continue;
      for (unsigned k = 0; k < sizeof(may_differ) / sizeof(may_differ[0]); ++k)
        known |= may_differ[k][0] == i && at >= may_differ[k][1] &&
            at < may_differ[k][1] + may_differ[k][2];
      if (!known) printf("object %u + 0x%x differs\n", i, at);
      assert(known);
    }
  }
  for (unsigned copy = 0; copy < 2; ++copy) {
    const APPLE_AGX_EXP208_RELOCATION_OBJECT *objects = copy ? n.active : n.objects;
    const unsigned char *work = objects[18].Data, *ta = objects[19].Data;
    const unsigned long long meta = n.ranges[5].Va;
    assert(get(ta + 0x3ec, 4) == (0xe000u | (s->layers - 1u)));
    assert(get(work + 0x180, 8) == 0x10281u && get(work + 0x6f0, 8) == 0x10281u);
    /* heap metadata itself unmoved, layer metadata right behind it */
    assert(get(work + 0x178, 8) == meta && get(ta + 0x68, 8) == (meta | 1ULL << 63));
    assert(get(work + 0x168, 8) == meta + 0x200 && get(ta + 0x98, 8) == meta + 0x200);
    assert(get(ta + 0x46c, 8) == AppleAgxG4TpcBytes(&n.render));
    assert(get(ta + 0x46c, 8) == s->layers * AppleAgxG4TpcBytes(&o.render));
  }
  /* The scene ranges hold what the hardware walks: Asahi's sizes x layers. */
  {
    const unsigned long long tilemap = get(n.objects[18].Data + 0x170, 8) >> 24;
    assert(n.required[4] >= tilemap * 16u * s->layers);
    assert(n.required[6] >= AppleAgxG4TpcBytes(&n.render));
    assert(n.required[5] >= 0x300u);
    for (unsigned i = 0; i < 9; ++i)
      if (i != 4 && i != 6) assert(n.required[i] == o.required[i]);
  }
  drop(&n);
  drop(&o);
}
static unsigned refused(JOB *j) {
  int ok = build(j);
  if (ok) { drop(j); return 0; }
  free(j->arena);
  return j->step;
}
static void limits(void) {
  static JOB j;
  SHAPE s = {64, 64, 6, 1, 32, 32, 1};
  APPLE_AGX_G4_NATIVE_RENDER r = {0};
  describe(&j, &s); j.attachments[0].Size = 64 * 64 * 4 * 6 - 1; assert(refused(&j) == 317);
  describe(&j, &s); j.attachments[1].Size -= 0x4000; assert(refused(&j) == 317); /* 5 depth layers */
  describe(&j, &s); j.attachments[2].Size -= 0x4000; assert(refused(&j) == 317); /* 5 stencil layers */
  describe(&j, &s); j.render.Depth.Stride = (2u << 14) | 1u; assert(refused(&j) == 317);
  describe(&j, &s); j.render.Depth.CompBase = DEPTH_VA + j.attachments[1].Size - 5 * 128;
  assert(refused(&j) == 317);
  j.render.Depth.CompBase -= 128; assert(refused(&j) == 0);
  describe(&j, &s); j.render.Layers = 0; assert(refused(&j));
  describe(&j, &s); j.render.Layers = 2049; assert(refused(&j));
  /* A range sized for one layer never carries six (TPC of 2048x2048). */
  s.w = s.h = 2048; describe(&j, &s);
  j.view.Process[6].Bytes = 0x10000; assert(refused(&j) == 2);

  /* What can be backed: shadow cubes and a full array of small slices yes,
   * a full array of large slices no, before anything is allocated. */
  r.UtileWidthPx = r.UtileHeightPx = 32; r.Samples = 1;
  r.WidthPx = r.HeightPx = 4096; r.Layers = 6; assert(AppleAgxG3PrivateSceneCanFit(&r));
  r.UtileWidthPx = r.UtileHeightPx = 16; assert(AppleAgxG3PrivateSceneCanFit(&r));
  r.UtileWidthPx = r.UtileHeightPx = 32;
  r.WidthPx = r.HeightPx = 512; r.Layers = 2048; assert(AppleAgxG3PrivateSceneCanFit(&r));
  r.WidthPx = r.HeightPx = 1024; assert(!AppleAgxG3PrivateSceneCanFit(&r));
  {
    APPLE_AGX_G4_ATTACHMENT a = {COLOR_VA, 1ULL << 32, 0, 0};
    assert(agx_win32_layered_refusal(1, &r, &a, 1, 4) == AGX_WIN32_LAYERED_TOO_BIG);
    r.Layers = 6; assert(agx_win32_layered_refusal(1, &r, &a, 1, 4) == AGX_WIN32_LAYERED_OK);
    r.Samples = 4; r.UtileWidthPx = r.UtileHeightPx = 16;
    assert(agx_win32_layered_refusal(1, &r, &a, 1, 4) == AGX_WIN32_LAYERED_OK);
    assert(agx_win32_layered_refusal(0, &r, &a, 1, 4) == AGX_WIN32_LAYERED_OFF);
    a.Size = 1024 * 1024 * 4; /* one layer bound, six rendered */
    assert(agx_win32_layered_refusal(1, &r, &a, 1, 4) == AGX_WIN32_LAYERED_TARGET);
  }
  unsetenv("APPLE_AGX_LAYERED_RENDER"); assert(!agx_win32_layered_enabled());
  setenv("APPLE_AGX_LAYERED_RENDER", "10", 1); assert(!agx_win32_layered_enabled());
  setenv("APPLE_AGX_LAYERED_RENDER", "1", 1); assert(agx_win32_layered_enabled());
}
/* The predicate is the pool's answer: what it admits an empty pool backs. */
static void storage(void) {
  static APPLE_AGX_G3_PRIVATE_POOL pool;
  static const unsigned size[] = {32, 512, 1024, 2048, 4096, 8192}, n[] = {2, 6, 64, 512, 1024, 2048};
  unsigned char *cpu = malloc(APPLE_AGX_G3_PRIVATE_UNITS * (size_t)APPLE_AGX_G3_PRIVATE_UNIT);
  unsigned yes = 0, no = 0;
  assert(cpu);
  for (unsigned i = 0; i < 6; ++i)
    for (unsigned k = 0; k < 6; ++k)
      for (unsigned u = 16; u <= 32; u += 16) {
        APPLE_AGX_G4_NATIVE_RENDER r = {0};
        APPLE_AGX_G3_PRIVATE_MANAGER m = {0};
        APPLE_AGX_G3_PRIVATE_SCENE s = {0};
        APPLE_AGX_G3_PRIVATE_EXTENT table[2];
        int fits, made;
        memset(&pool, 0, sizeof(pool));
        r.WidthPx = r.HeightPx = (unsigned short)size[i];
        r.Layers = (unsigned short)n[k]; r.Samples = 1;
        r.UtileWidthPx = r.UtileHeightPx = (unsigned char)u;
        fits = AppleAgxG3PrivateSceneCanFit(&r);
        assert(AppleAgxG3PrivateAllocate(&pool, 7, 0x10000, &table[0]) &&
               AppleAgxG3PrivateAllocate(&pool, 7, 0x10000, &table[1]));
        (void)AppleAgxG3PrivateRaiseOwnerLimit(&pool, 7, AppleAgxG3PrivateSceneLimitUnits(&r, 0));
        made = AppleAgxG3PrivatePrepare(&pool, 7, cpu, 0x1110000000ULL & ~0x01ffffffULL, &r, &m, &s);
        assert(made == fits);
        if (made) {
          APPLE_AGX_G4_NATIVE_RENDER fewer = r, more = r;
          assert(AppleAgxG3PrivateSceneFits(&s, &r, m.Blocks) == 1);
          fewer.Layers = 1;
          assert(AppleAgxG3PrivateSceneFits(&s, &fewer, m.Blocks) ||
                 AppleAgxG4TpcBytes(&fewer) * 8 > s.Ranges[6].Bytes);
          more.Layers = 2048;
          if (s.Ranges[6].Bytes < AppleAgxG4TpcBytes(&more))
            assert(!AppleAgxG3PrivateSceneFits(&s, &more, m.Blocks));
        }
        ++*(made ? &yes : &no);
      }
  assert(yes && no);
  free(cpu);
}
static void layered(void) {
  static const unsigned n[] = {2, 6, 2048};
  for (unsigned i = 0; i < 3; ++i) {
    compare(&(SHAPE){32, 32, n[i], 1, 32, 32, 0});
    compare(&(SHAPE){256, 128, n[i], 1, 32, 32, 1});
    compare(&(SHAPE){200, 100, n[i], 4, 16, 16, 1});
  }
  compare(&(SHAPE){1024, 1024, 6, 1, 32, 32, 1});
  compare(&(SHAPE){2048, 2048, 6, 2, 32, 16, 1});
  limits();
  storage();
}
