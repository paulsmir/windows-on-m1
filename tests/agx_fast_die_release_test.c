/* TH1 contract (GPU-THERM-1): the fast-die0 release temperature is ONE logical parameter with two firmware copies -
 * HwDataA 0x8b4 (fast_die0_release_temp_cc) and RegionC/Globals 0x8a6c (fast_die0_release_temp), both 8000 in the
 * profile. A value is applied to BOTH or to NEITHER: range 7500..9380, profile/layout guard on both copies and on the
 * adjacent target words (HwDataA 0x908 / RegionC 0x8a68 = 9880), short or missing objects refused. */
#include <assert.h>
#include <string.h>
#include "apple_agx_hwdata_profile.h"
static unsigned rd(const unsigned char *p, unsigned o) { return p[o] | p[o+1] << 8 | p[o+2] << 16 | (unsigned)p[o+3] << 24; }
static void wr(unsigned char *p, unsigned o, unsigned v) { p[o] = v; p[o+1] = v >> 8; p[o+2] = v >> 16; p[o+3] = v >> 24; }
static unsigned char a[AGX_HWDATA_A_BYTES], c[AGX_REGIONC_FAST_DIE_BYTES_MIN + 64], a0[sizeof a], c0[sizeof c];
static void fresh(void) {
  unsigned i; for (i = 0; i < sizeof a; i++) a[i] = AgxHwdataAProfile[i];
  memset(c, 0, sizeof c); wr(c, 0x8a68u, 9880u); wr(c, 0x8a6cu, 8000u); wr(c, 0x8a70u, 0xffffff24u);
  memcpy(a0, a, sizeof a); memcpy(c0, c, sizeof c); }
static int same(void) { return !memcmp(a, a0, sizeof a) && !memcmp(c, c0, sizeof c); }
int main(void) {
  unsigned bad[] = {0u, 7499u, 9381u, 10000u, 0xffffffffu}, good[] = {7500u, 8000u, 8700u, 9380u}, k;
  fresh();
  assert(rd(a, AGX_HWDATA_A_FAST_DIE0_RELEASE) == 8000u && rd(a, AGX_HWDATA_A_FAST_DIE0_TARGET) == 9880u);
  for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
    assert(!AgxFastDieReleaseValid(bad[k]));
    fresh(); assert(!AgxFastDieReleaseApply(a, sizeof a, c, sizeof c, bad[k])); assert(same()); }
  for (k = 0; k < sizeof good / sizeof good[0]; k++) {
    assert(AgxFastDieReleaseValid(good[k]));
    fresh(); assert(AgxFastDieReleaseApply(a, sizeof a, c, sizeof c, good[k]));
    assert(rd(a, AGX_HWDATA_A_FAST_DIE0_RELEASE) == good[k] && rd(c, AGX_REGIONC_FAST_DIE0_RELEASE) == good[k]);
    a[AGX_HWDATA_A_FAST_DIE0_RELEASE] = a0[AGX_HWDATA_A_FAST_DIE0_RELEASE]; a[AGX_HWDATA_A_FAST_DIE0_RELEASE+1] = a0[AGX_HWDATA_A_FAST_DIE0_RELEASE+1];
    c[AGX_REGIONC_FAST_DIE0_RELEASE] = c0[AGX_REGIONC_FAST_DIE0_RELEASE]; c[AGX_REGIONC_FAST_DIE0_RELEASE+1] = c0[AGX_REGIONC_FAST_DIE0_RELEASE+1];
    assert(same()); /* nothing else changed */ }
  /* guards: either copy or either target word not the profile value -> nothing written in EITHER object */
  fresh(); wr(c, 0x8a6cu, 8100u); memcpy(c0, c, sizeof c); assert(!AgxFastDieReleaseApply(a, sizeof a, c, sizeof c, 8700u)); assert(same());
  fresh(); wr(c, 0x8a68u, 9000u); memcpy(c0, c, sizeof c); assert(!AgxFastDieReleaseApply(a, sizeof a, c, sizeof c, 8700u)); assert(same());
  fresh(); wr(a, AGX_HWDATA_A_FAST_DIE0_RELEASE, 8100u); memcpy(a0, a, sizeof a); assert(!AgxFastDieReleaseApply(a, sizeof a, c, sizeof c, 8700u)); assert(same());
  fresh(); assert(!AgxFastDieReleaseApply(0, sizeof a, c, sizeof c, 8700u)); assert(!AgxFastDieReleaseApply(a, sizeof a, 0, sizeof c, 8700u));
  assert(!AgxFastDieReleaseApply(a, AGX_HWDATA_A_BYTES - 1, c, sizeof c, 8700u)); assert(!AgxFastDieReleaseApply(a, sizeof a, c, AGX_REGIONC_FAST_DIE_BYTES_MIN - 1, 8700u)); assert(same());
  return 0;
}
