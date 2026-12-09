#include "render_etw.h"

/* T3: host-compilable (no ETW headers); the KMD holds JobTimingLock. */
int AdmissionEtwQueuePush(ADMISSION_ETW_QUEUE *queue, unsigned int fence,
    unsigned int completion) {
  int room = 1;
  ADMISSION_ETW_PENDING_JOB *job;
  if (!queue || !fence) return 0;
  if (queue->Count == ADMISSION_ETW_PENDING) {
    queue->Head = (queue->Head + 1u) % ADMISSION_ETW_PENDING;
    --queue->Count;
    ++queue->Dropped;
    room = 0;
  }
  job = &queue->Job[(queue->Head + queue->Count) % ADMISSION_ETW_PENDING];
  job->Fence = fence;
  job->Completion = completion;
  ++queue->Count;
  return room;
}

int AdmissionEtwQueuePop(ADMISSION_ETW_QUEUE *queue,
    ADMISSION_ETW_PENDING_JOB *out) {
  if (!queue || !out || queue->Count == 0u) return 0;
  *out = queue->Job[queue->Head];
  queue->Head = (queue->Head + 1u) % ADMISSION_ETW_PENDING;
  --queue->Count;
  return 1;
}
