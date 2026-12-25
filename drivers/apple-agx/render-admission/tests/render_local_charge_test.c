#include "render_local_charge.h"

#include <assert.h>
#include <string.h>

#define MIB (1ull << 20)
#define FRAME 0xfa0000ull /* 2560x1600x4 */
#define SEGMENT (311ull * MIB)

int main(void) {
  static ADMISSION_LOCAL_CHARGE_TABLE t;
  const unsigned long long limit = AdmissionLocalChargeLimit(SEGMENT, FRAME);
  unsigned int slot[32], i, n = 0u, first;
  assert(limit == SEGMENT - 3ull * FRAME);
  assert(AdmissionLocalChargeLimit(64ull * MIB, FRAME) == 64ull * MIB);
  /* Portal 2 before the placement change: 53.1 MiB of small surfaces, then
   * full-screen ones. The creation VidMm killed the device for is refused. */
  first = AdmissionLocalChargeAdd(&t, 6104u, 531ull * MIB / 10ull, limit);
  assert(first == 1u);
  while ((slot[n] = AdmissionLocalChargeAdd(&t, 6104u, FRAME, limit)) !=
         ADMISSION_LOCAL_CHARGE_REFUSED) {
    assert(slot[n] == first);
    ++n;
  }
  assert(n == 13u && t.Refusals == 1u); /* 256.2 MiB held, 271.9 refused */
  /* Another process is not judged by the first one's bytes. */
  assert(AdmissionLocalChargeAdd(&t, 1364u, 3ull * FRAME, limit) == 2u);
  /* A release makes room again and does not touch the other process. */
  AdmissionLocalChargeRelease(&t, slot[0], FRAME);
  assert(AdmissionLocalChargeAdd(&t, 6104u, FRAME, limit) == first);
  assert(t.Slots[1].Bytes == 3ull * FRAME);
  /* A slot is free only when its last byte is gone, then any process has it. */
  for (i = 0u; i < n; ++i) AdmissionLocalChargeRelease(&t, first, FRAME);
  assert(t.Slots[0].Bytes == 531ull * MIB / 10ull);
  AdmissionLocalChargeRelease(&t, first, 531ull * MIB / 10ull);
  assert(t.Slots[0].Bytes == 0ull);
  assert(AdmissionLocalChargeAdd(&t, 1364u, FRAME, limit) == 2u);
  assert(AdmissionLocalChargeAdd(&t, 7u, FRAME, limit) == 1u);
  /* A triple-buffered full-screen game stays far below the limit. */
  assert(AdmissionLocalChargeAdd(&t, 8u, 3ull * FRAME, limit) == 3u);
  /* A full table does not refuse, and its answer releases nothing. */
  for (i = 3u; i < ADMISSION_LOCAL_CHARGE_SLOTS; ++i)
    assert(AdmissionLocalChargeAdd(&t, 100u + i, FRAME, limit) == i + 1u);
  assert(AdmissionLocalChargeAdd(&t, 999u, FRAME, limit) ==
         ADMISSION_LOCAL_CHARGE_UNCOUNTED);
  AdmissionLocalChargeRelease(&t, ADMISSION_LOCAL_CHARGE_UNCOUNTED, FRAME);
  AdmissionLocalChargeRelease(&t, ADMISSION_LOCAL_CHARGE_REFUSED, FRAME);
  assert(t.Slots[0].Bytes == FRAME);
  assert(AdmissionLocalChargeAdd(&t, 100u, 0ull, limit) ==
         ADMISSION_LOCAL_CHARGE_UNCOUNTED);
  assert(AdmissionLocalChargeAdd(&t, 100u, ~0ull, limit) ==
         ADMISSION_LOCAL_CHARGE_REFUSED);
  return 0;
}
