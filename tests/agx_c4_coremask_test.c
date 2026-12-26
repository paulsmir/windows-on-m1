/* C4 (B8 lever, TA core mask from the GPU ID registers): the shared, KMD-free contract
 * (apple_agx_ta_core_mask.h). Ported from the B6L test (c5ebf6e8f), B8 part only. */
#include <assert.h>
#include <string.h>
#include "apple_agx_ta_core_mask.h"

static void put32(unsigned char *p, unsigned v) { memcpy(p, &v, 4); }
static unsigned get32(const unsigned char *p) { unsigned v; memcpy(&v, p, 4); return v; }

/* J313 ID registers as EXP1317 read them: G13 (ID_VERSION[31:24] = 4), 8
 * cores per cluster, one cluster, CORE_MASK_0 0xfe (core 0 fused off). */
#define IDV 0x04000000u
#define CNT 0x00000808u
#define CLU 0x00001000u

static void ta_core_mask(void) {
  unsigned packed[2] = {9u, 9u};
  unsigned char ta[0x600];
  unsigned char before[sizeof(ta)];
  unsigned i;
  /* topology: only the one-cluster G13 model, no stray bits */
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(packed[0] == 0xfeu && packed[1] == 0u);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0x1feu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(packed[0] == 0u && packed[1] == 0u);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0u, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 1u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, 0x2000u, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(0x05000000u, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, 0) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  /* apply over the captured template form: only the two words change */
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_OK);
  for (i = 0; i < sizeof(ta); ++i) ta[i] = (unsigned char)(i * 7u + 3u);
  put32(ta + 0xa8, 0xffffffffu); put32(ta + 0xac, 0xffffffffu);
  memcpy(before, ta, sizeof(ta));
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(get32(ta + 0xa8) == 0xfeu && get32(ta + 0xac) == 0u);
  for (i = 0; i < sizeof(ta); ++i)
    if (i < 0xa8 || i >= 0xb0) assert(ta[i] == before[i]);
  /* idempotent on the applied form */
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(get32(ta + 0xa8) == 0xfeu && get32(ta + 0xac) == 0u);
  /* layout guard: any other content writes nothing */
  put32(ta + 0xa8, 0x12345678u); put32(ta + 0xac, 0xffffffffu);
  memcpy(before, ta, sizeof(ta));
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT);
  assert(!memcmp(before, ta, sizeof(ta)));
  put32(ta + 0xa8, 0xfeu); put32(ta + 0xac, 0xffffffffu); /* half applied */
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT);
  /* short / missing object, empty mask */
  assert(AppleAgxTaCoreMaskApply(ta, 0xaf, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT);
  assert(AppleAgxTaCoreMaskApply(0, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT);
  {
    unsigned zero[2] = {0u, 0u};
    assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), zero) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  }
}

int main(void) {
  ta_core_mask();
  return 0;
}
