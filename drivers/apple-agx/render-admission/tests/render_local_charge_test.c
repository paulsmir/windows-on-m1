#include "render_local_charge.h"

#include <assert.h>

#define MIB (1ull << 20)
#define FRAME 0xfa0000ull /* 2560x1600x4 */
#define SEGMENT (311ull * MIB)
#define REFUSED ADMISSION_LOCAL_CHARGE_REFUSED
#define UNCOUNTED ADMISSION_LOCAL_CHARGE_UNCOUNTED

int main(void) {
  static ADMISSION_LOCAL_CHARGE_TABLE t;
  unsigned int i, n = 0u;
  /* DWM or a browser: shared surfaces far beyond the segment, most of them
   * trimmed. Created today, so never refused, only recorded. */
  for (i = 0u; i < 40u; ++i)
    assert(AdmissionLocalChargeAdd(&t, 1364u, FRAME, 0, SEGMENT) == 1u);
  assert(t.Refusals == 0u && t.HighBytes == 40ull * FRAME && t.HighProcess == 1364u);
  assert(t.HighPrimaryBytes == 0ull);
  /* Its own flip chain is not judged by these surfaces ... */
  for (i = 0u; i < 4u; ++i)
    assert(AdmissionLocalChargeAdd(&t, 1364u, FRAME, 1, SEGMENT) == 1u);
  /* ... nor by another process's primaries. Those alone cannot all fit from
   * the 20th full-screen buffer on: 19 are 296.9 MiB, 20 are 312.5. */
  while (AdmissionLocalChargeAdd(&t, 6104u, FRAME, 1, SEGMENT) != REFUSED) ++n;
  assert(n == 19u && t.Refusals == 1u && t.HighPrimaryBytes == 19ull * FRAME &&
         t.HighPrimaryProcess == 6104u);
  /* The refused one is not counted, a surface is still created, a release
   * makes room, and the switch (limit 0) refuses nothing. */
  assert(t.Slots[1].PrimaryBytes == 19ull * FRAME);
  assert(AdmissionLocalChargeAdd(&t, 6104u, FRAME, 0, SEGMENT) == 2u);
  AdmissionLocalChargeRelease(&t, 2u, FRAME, 1);
  assert(AdmissionLocalChargeAdd(&t, 6104u, FRAME, 1, SEGMENT) == 2u);
  assert(AdmissionLocalChargeAdd(&t, 6104u, FRAME, 1, 0ull) == 2u);
  /* A slot is free when the last byte is gone; the next process starts at 0. */
  for (i = 0u; i < 20u; ++i) AdmissionLocalChargeRelease(&t, 2u, FRAME, 1);
  assert(t.Slots[1].Bytes == FRAME && t.Slots[1].PrimaryBytes == 0ull);
  AdmissionLocalChargeRelease(&t, 2u, FRAME, 0);
  assert(t.Slots[1].Bytes == 0ull);
  assert(AdmissionLocalChargeAdd(&t, 7u, FRAME, 1, SEGMENT) == 2u);
  assert(t.Slots[1].PrimaryBytes == FRAME && t.Slots[1].ProcessId == 7u);
  assert(t.Slots[0].Bytes == 44ull * FRAME);
  /* A full table does not refuse, and its answer releases nothing. */
  for (i = 2u; i < ADMISSION_LOCAL_CHARGE_SLOTS; ++i)
    assert(AdmissionLocalChargeAdd(&t, 100u + i, FRAME, 1, SEGMENT) == i + 1u);
  assert(AdmissionLocalChargeAdd(&t, 999u, FRAME, 1, SEGMENT) == UNCOUNTED);
  assert(t.Uncounted == 1u);
  AdmissionLocalChargeRelease(&t, UNCOUNTED, FRAME, 1);
  AdmissionLocalChargeRelease(&t, REFUSED, FRAME, 1);
  assert(t.Slots[0].Bytes == 44ull * FRAME);
  assert(AdmissionLocalChargeAdd(&t, 102u, 0ull, 1, SEGMENT) == UNCOUNTED);
  assert(AdmissionLocalChargeAdd(&t, 102u, ~0ull, 1, SEGMENT) == REFUSED);
  AdmissionLocalChargePool(&t, FRAME, 1);
  AdmissionLocalChargePool(&t, FRAME, 0);
  assert(t.PoolCount == 1u && t.FallbackCount == 1u && t.PoolBytes == FRAME &&
         t.FallbackBytes == FRAME);
  return 0;
}
