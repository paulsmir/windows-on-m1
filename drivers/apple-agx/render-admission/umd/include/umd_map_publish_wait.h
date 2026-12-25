#ifndef UMD_MAP_PUBLISH_WAIT_H
#define UMD_MAP_PUBLISH_WAIT_H

#include "apple_agx_g3_copy_abi.h"

/* EXP3276 (Portal 2, D3D9On12): two removed devices, one pattern. The process
 * had submitted nothing to the GPU for 6.0 s and 11.3 s (level load) when it
 * used an allocation it had just made resident. Paging fences had completed,
 * yet the KMD had been given no page-table entry for the allocation: neither
 * a pool page nor any other. The proof was repeated 1.8 ms and 3.6 ms later
 * and the device was removed. VidMm had not failed a paging operation and
 * segment 3 was a quarter full, so this is not memory pressure.
 *
 * VidMm publishes page-table entries of a device when it schedules it
 * (EXP1003: a touch is needed after the paging fence). When it does so for a
 * device that was idle for seconds is not documented; that it needs longer
 * than one touch there is what the two traces show, why is not known.
 *
 * So "resident for us, no entry anywhere" is a state to wait in, not a
 * refusal: touch and ask again with a growing pause until the entries appear
 * or ADMISSION_UMD_PUBLISH_WAIT_MS is over. Entries outside the pool are a
 * placement and stay with the repair in umd_cpu_pool_rehome.h. The wait
 * admits nothing: the complete native proof runs again after it. */
#define ADMISSION_UMD_PUBLISH_WAIT_MS 2000u
#define ADMISSION_UMD_PUBLISH_PAUSE_MAX_MS 16u

/* The KMD's placement census (version 4) says: some page has no entry, and
 * no page lies outside the pool. */
static inline int AdmissionUmdPublishPending(const APPLE_AGX_G3_NATIVE_QUERY *q) {
  return q->Ready == 0u && q->Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_RESIDENT &&
         (q->Reserved2 >> 32) == 0ull;
}

/* Pause before touch number Poll (0 first): 1, 2, 4, 8, 16, 16, ... ms. */
static inline unsigned AdmissionUmdPublishPause(unsigned Poll) {
  return Poll < 4u ? 1u << Poll : ADMISSION_UMD_PUBLISH_PAUSE_MAX_MS;
}

#endif
