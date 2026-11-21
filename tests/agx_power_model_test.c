/* CAL1 contract (apple_agx_power_model.h): (1) the integer float32 emulation equals the C float operations macOS's
 * kext uses, over the whole J313-class input range; (2) from the J313 ADT perf-states (the pinned profile inputs) the
 * model equals the words macOS 13.5 wrote (A13 EXP2870): max_power 19803, k, rel_max_powers, hws1; (3) the eFuse decode
 * on synthetic words (no per-unit value here), refusal of implausible fields, fallback to 1000 / 45; (4) Apply writes
 * every copy in HwDataA, HwDataB and RegionC or nothing, and nothing else. Build: -ffp-contract=off. */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "apple_agx_power_model.h"
static unsigned fb(float f) { unsigned u; memcpy(&u, &f, 4); return u; }
static float bf(unsigned u) { float f; memcpy(&f, &u, 4); return f; }
static unsigned rd(const unsigned char *p, unsigned o) { return p[o] | p[o+1] << 8 | p[o+2] << 16 | (unsigned)p[o+3] << 24; }
static void wr(unsigned char *p, unsigned o, unsigned v) { p[o] = v; p[o+1] = v >> 8; p[o+2] = v >> 16; p[o+3] = v >> 24; }
static unsigned char a[AGX_HWDATA_A_BYTES], b[AGX_HWDATA_B_BYTES], c[AGX_POWER_C_BYTES_MIN + 64];
static unsigned char a0[sizeof a], b0[sizeof b], c0[sizeof c];
static void fresh(void) {
  unsigned i;
  memcpy(a, AgxHwdataAProfile, sizeof a); memcpy(b, AgxHwdataBProfile, sizeof b);
  memset(c, 0x5a, sizeof c); wr(c, AGX_POWER_C_MAX_POWER, 19551u); wr(c, AGX_POWER_C_MAX_POWER_2, 19551u);
  for (i = 0; i < 7; i++) wr(c, AGX_POWER_C_HWS1 + 4 * i, AgxPowerProfileHws1[i]);
  memcpy(a0, a, sizeof a); memcpy(b0, b, sizeof b); memcpy(c0, c, sizeof c); }
static int same(void) { return !memcmp(a, a0, sizeof a) && !memcmp(b, b0, sizeof b) && !memcmp(c, c0, sizeof c); }
static APPLE_AGX_CONFIG_SNAPSHOT j313(void) {
  static const unsigned v[7] = {400, 612, 650, 687, 778, 871, 943}, mhz[7] = {0, 396, 528, 720, 924, 1128, 1278};
  APPLE_AGX_CONFIG_SNAPSHOT s; unsigned i; memset(&s, 0, sizeof s);
  s.PerfStateCount = 7; s.PerfStateTableCount = 1; s.BasePstate = 1; s.MaxPstate = 6; s.PowerSamplePeriodMs = 8;
  for (i = 0; i < 7; i++) { s.PerfStates[i].VoltageMv = v[i]; s.PerfStates[i].FrequencyHz = mhz[i] * 1000000u; }
  return s; }
int main(void) {
  static const float sc[6] = {6.3f, 8.0f, 10.8f, 15.0f, 19.8f, 21.0f};
  static const unsigned scb[6] = {AGX_POWER_FLOAT_6_3, AGX_POWER_FLOAT_8_0, AGX_POWER_FLOAT_10_8, AGX_POWER_FLOAT_15_0,
                                  AGX_POWER_FLOAT_19_8, AGX_POWER_FLOAT_21_0};
  unsigned v, k, mhz, n = 0;
  /* (1) emulation == C float, J313-class domain and beyond */
  for (k = 0; k < 6; k++) assert(fb(sc[k]) == scb[k]);
  assert(fb(0.003f) == AGX_POWER_FLOAT_0_003 && fb(21e6f) == AGX_POWER_FLOAT_21E6);
  for (v = 1; v <= 4000; v++) for (k = 0; k < 6; k++) {
    volatile float p = (float)v * sc[k];
    assert((unsigned)p == AgxF32TruncU32(AgxF32Mul(AgxF32FromU32(v), AgxF32FromBits(scb[k])))); n++; }
  for (v = 1; v <= 200000; v++) {
    volatile float q = 600.0f / (float)v;
    assert(fb(q) == AgxF32Bits(AgxF32Div(AgxF32FromU32(600), AgxF32FromU32(v)))); n++; }
  for (v = 300; v <= 1500; v++) for (mhz = 50; mhz <= 3000; mhz += 7) {
    volatile float d = (float)(v * mhz) * 0.003f; volatile float q = 21e6f / d;
    assert((unsigned)q == AgxF32TruncU32(AgxF32Div(AgxF32FromBits(AGX_POWER_FLOAT_21E6),
           AgxF32Mul(AgxF32FromU32(v * mhz), AgxF32FromBits(AGX_POWER_FLOAT_0_003))))); n++; }
  for (v = 1; v <= 5000; v++) assert(fb((float)(2 * v)) == AgxF32Bits(AgxF32FromU32(2 * v)));
  /* (2) J313 perf-states -> macOS 13.5's words */
  {
    APPLE_AGX_CONFIG_SNAPSHOT s = j313(); AGX_POWER_MODEL m;
    static const unsigned rel[7] = {0, 19, 26, 37, 58, 87, 100};
    static const unsigned hws1[7] = {0xffffffffu, 0x70d3, 0x4fac, 0x3747, 0x2609, 0x1bd4, 0x16b0};
    assert(AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
    assert(m.MaxPower == 19803u && m.MaxPowerFloat == 0x469ab600u && m.K == 0xbcf8346fu);
    for (k = 0; k < 7; k++) assert(m.RelMaxPowers[k] == rel[k] && m.Hws1[k] == hws1[k]);
    assert(m.LeakSource == AGX_POWER_LEAK_FALLBACK && m.CoreLeak == fb(1000.0f) && m.SramLeak == fb(45.0f));
    /* refused states: wrong count, a voltage out of range or decreasing, a non-MHz frequency */
    s = j313(); s.PerfStateCount = 6; assert(!AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
    s = j313(); s.PerfStates[6].VoltageMv = 2000; assert(!AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
    s = j313(); s.PerfStates[5].VoltageMv = 950; assert(!AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
    s = j313(); s.PerfStates[3].FrequencyHz += 1; assert(!AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
  }
  /* (3) eFuse decode on synthetic words */
  {
    APPLE_AGX_CONFIG_SNAPSHOT s = j313(); AGX_POWER_MODEL m; unsigned cl = 0, sl = 0;
    unsigned long long w80 = 0x0004512fULL | (0xabcdULL << 32); /* core 0x12f, sram 0x45; high bits ignored */
    unsigned long long w4e8 = (0x2a0ULL << 28) | (0x31ULL << 40);
    assert(AgxPowerLeakFromFuse(w80, 0, 8, &cl, &sl) && bf(cl) == 2.0f * 0x130 && bf(sl) == 0.5f * 0x46);
    assert(AgxPowerLeakFromFuse(0, w4e8, 7, &cl, &sl) && bf(cl) == 2.0f * 0x2a1 && bf(sl) == 0.5f * 0x32);
    assert(!AgxPowerLeakFromFuse(0, 0, 8, &cl, &sl));                      /* unprogrammed */
    assert(!AgxPowerLeakFromFuse(0x3fffffULL, 0, 8, &cl, &sl));            /* all ones */
    assert(!AgxPowerLeakFromFuse(0x0000703fULL, 0, 8, &cl, &sl));          /* core field below the minimum */
    assert(!AgxPowerLeakFromFuse(w80, 0, 6, &cl, &sl));                    /* unknown core count */
    assert(AgxPowerModelBuild(&s, 1, w80, 0, 8, &m) && m.LeakSource == AGX_POWER_LEAK_FUSE && bf(m.CoreLeak) == 608.0f);
    assert(AgxPowerModelBuild(&s, 1, 0, 0, 8, &m) && m.LeakSource == AGX_POWER_LEAK_FALLBACK && m.CoreLeak == fb(1000.0f));
    assert(AgxPowerModelBuild(&s, 0, w80, 0, 8, &m) && m.LeakSource == AGX_POWER_LEAK_FALLBACK);
  }
  /* (4) Apply: every copy or nothing, nothing else */
  {
    APPLE_AGX_CONFIG_SNAPSHOT s = j313(); AGX_POWER_MODEL m; unsigned i, j;
    static const unsigned u32o[6] = {0x6a4, 0x73c, 0xe88, 0xe8c, 0xe90, 0xfc8}, f32o[2] = {0x680, 0xfc4};
    assert(AgxPowerModelBuild(&s, 0, 0, 0, 8, &m));
    fresh();
    assert(rd(a, 0xed0) == AGX_POWER_PROFILE_ZONE_NEGINV && rd(b, 0xcd0 + 6 * 0x20 + 4) == 943u);
    assert(AgxPowerModelApply(a, sizeof a, b, sizeof b, c, sizeof c, &m));
    for (i = 0; i < 6; i++) assert(rd(a, u32o[i]) == 19803u);
    for (i = 0; i < 2; i++) assert(rd(a, f32o[i]) == 0x469ab600u);
    assert(rd(c, AGX_POWER_C_MAX_POWER) == 19803u && rd(c, AGX_POWER_C_MAX_POWER_2) == 19803u && rd(a, 0x68c) == 0xbcf8346fu);
    assert(rd(a, 0xed0) == 0x3f7ff678u && rd(a, 0xed4) == 0x39188528u); /* macOS order */
    assert(rd(a, 0x416c) == fb(1000.0f) && rd(a, 0x418c) == fb(45.0f));  /* no fuse: today's leak */
    for (i = 0; i < 7; i++) {
      assert(rd(a, 0x3a9c + 4 * i) == m.Hws1[i] && rd(c, 0x8b0c + 4 * i) == m.Hws1[i] && rd(b, 0xf90 + 4 * i) == m.RelMaxPowers[i]);
      assert(rd(b, 0xcd0 + 0x20 * i) == rd(b0, 0xcd0 + 0x20 * i)); /* column 0 kept */
      for (j = 1; j < 8; j++) assert(rd(b, 0xcd0 + 0x20 * i + 4 * j) == 0u);
    }
    /* restore the written words: nothing else changed */
    for (i = 0; i < 6; i++) wr(a, u32o[i], rd(a0, u32o[i]));
    for (i = 0; i < 2; i++) wr(a, f32o[i], rd(a0, f32o[i]));
    wr(c, AGX_POWER_C_MAX_POWER, 19551u); wr(c, AGX_POWER_C_MAX_POWER_2, 19551u);
    wr(a, 0x68c, rd(a0, 0x68c)); wr(a, 0xed0, rd(a0, 0xed0)); wr(a, 0xed4, rd(a0, 0xed4));
    for (i = 0; i < 7; i++) {
      wr(a, 0x3a9c + 4 * i, rd(a0, 0x3a9c + 4 * i)); wr(c, 0x8b0c + 4 * i, rd(c0, 0x8b0c + 4 * i));
      wr(b, 0xf90 + 4 * i, rd(b0, 0xf90 + 4 * i));
      for (j = 1; j < 8; j++) wr(b, 0xcd0 + 0x20 * i + 4 * j, rd(b0, 0xcd0 + 0x20 * i + 4 * j));
    }
    assert(same());
    /* applying twice refuses (the words are no longer the builder's) and writes nothing */
    fresh(); assert(AgxPowerModelApply(a, sizeof a, b, sizeof b, c, sizeof c, &m));
    memcpy(a0, a, sizeof a); memcpy(b0, b, sizeof b); memcpy(c0, c, sizeof c);
    assert(!AgxPowerModelApply(a, sizeof a, b, sizeof b, c, sizeof c, &m)); assert(same());
    /* guards: any single guarded word not the builder value, in any object -> nothing written anywhere */
    {
      struct { unsigned char *p; unsigned o; } g[] = {{a, 0x6a4}, {a, 0xfc4}, {a, 0x68c}, {a, 0xed4}, {a, 0x418c},
        {a, 0x3ab4}, {c, AGX_POWER_C_MAX_POWER_2}, {c, AGX_POWER_C_HWS1 + 8}, {b, 0xf9c}, {b, 0xcd0 + 3 * 0x20 + 12}};
      for (i = 0; i < sizeof g / sizeof g[0]; i++) {
        fresh(); wr(g[i].p, g[i].o, rd(g[i].p, g[i].o) ^ 1u);
        memcpy(a0, a, sizeof a); memcpy(b0, b, sizeof b); memcpy(c0, c, sizeof c);
        assert(!AgxPowerModelApply(a, sizeof a, b, sizeof b, c, sizeof c, &m)); assert(same());
      }
    }
    fresh();
    assert(!AgxPowerModelApply(0, sizeof a, b, sizeof b, c, sizeof c, &m));
    assert(!AgxPowerModelApply(a, sizeof a - 1, b, sizeof b, c, sizeof c, &m));
    assert(!AgxPowerModelApply(a, sizeof a, b, sizeof b - 1, c, sizeof c, &m));
    assert(!AgxPowerModelApply(a, sizeof a, b, sizeof b, c, AGX_POWER_C_BYTES_MIN - 1, &m));
    assert(same());
  }
  printf("POWER_MODEL_OK checks=%u\n", n);
  return 0;
}
