/* HWS3 contract (INITDATA-DIFF-13.5): HwDataShared3 has two firmware copies - HwDataA 0x407c and Globals/RegionC
 * 0x90f0 - both in the m1n1 builder's enabled form (unk_0 1, unk_4 500, unk_8 0, table 16 x 0, unk_4c 1). Off = macOS
 * 13.5's form: the three words 0, in BOTH copies or in NEITHER; anything else in either copy refuses; short or missing
 * objects refuse; no other byte changes. */
#include <assert.h>
#include <string.h>
#include "apple_agx_hwdata_profile.h"
static unsigned rd(const unsigned char *p, unsigned o) { return p[o] | p[o+1] << 8 | p[o+2] << 16 | (unsigned)p[o+3] << 24; }
static void wr(unsigned char *p, unsigned o, unsigned v) { p[o] = v; p[o+1] = v >> 8; p[o+2] = v >> 16; p[o+3] = v >> 24; }
static unsigned char a[AGX_HWDATA_A_BYTES], c[AGX_REGIONC_HWS3_BYTES_MIN + 64], a0[sizeof a], c0[sizeof c];
static void fresh(void) {
  unsigned i; for (i = 0; i < sizeof a; i++) a[i] = AgxHwdataAProfile[i];
  memset(c, 0, sizeof c); wr(c, 0x90f0u, 1u); wr(c, 0x90f4u, 500u); wr(c, 0x913cu, 1u); wr(c, 0x9148u, 1u); wr(c, 0x90bcu, 0x00c00007u);
  memcpy(a0, a, sizeof a); memcpy(c0, c, sizeof c); }
static int same(void) { return !memcmp(a, a0, sizeof a) && !memcmp(c, c0, sizeof c); }
int main(void) {
  static const unsigned words[3] = {0x0u, 0x4u, 0x4cu};
  unsigned i, k;
  fresh();
  /* the generated profile really is the builder's enabled-with-zero-table form */
  assert(rd(a, 0x407cu) == 1u && rd(a, 0x4080u) == 500u && rd(a, 0x40c8u) == 1u);
  for (i = 0x4084u; i < 0x40c8u; i++) assert(a[i] == 0);
  assert(AgxHws3OffApply(a, sizeof a, c, sizeof c));
  for (k = 0; k < 3; k++) { assert(rd(a, 0x407cu + words[k]) == 0u); assert(rd(c, 0x90f0u + words[k]) == 0u); }
  /* nothing else changed */
  for (k = 0; k < 3; k++) { wr(a, 0x407cu + words[k], rd(a0, 0x407cu + words[k])); wr(c, 0x90f0u + words[k], rd(c0, 0x90f0u + words[k])); }
  assert(same());
  /* applying twice refuses (already off is not the builder form) and writes nothing */
  fresh(); assert(AgxHws3OffApply(a, sizeof a, c, sizeof c)); memcpy(a0, a, sizeof a); memcpy(c0, c, sizeof c);
  assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  /* guards: any word of either copy not the builder form -> nothing written in EITHER object */
  fresh(); wr(c, 0x90f4u, 400u); memcpy(c0, c, sizeof c); assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  fresh(); wr(c, 0x90fcu, 7u); memcpy(c0, c, sizeof c); assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  fresh(); wr(c, 0x90f8u, 5u); memcpy(c0, c, sizeof c); assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  fresh(); wr(a, 0x40c8u, 0u); memcpy(a0, a, sizeof a); assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  fresh(); wr(a, 0x40c4u, 10700u); memcpy(a0, a, sizeof a); assert(!AgxHws3OffApply(a, sizeof a, c, sizeof c)); assert(same());
  fresh(); assert(!AgxHws3OffApply(0, sizeof a, c, sizeof c)); assert(!AgxHws3OffApply(a, sizeof a, 0, sizeof c));
  assert(!AgxHws3OffApply(a, AGX_HWDATA_A_BYTES - 1, c, sizeof c)); assert(!AgxHws3OffApply(a, sizeof a, c, AGX_REGIONC_HWS3_BYTES_MIN - 1));
  assert(same());
  return 0;
}
