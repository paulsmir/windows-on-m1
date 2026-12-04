#include "render_pool_probe.h"

#define ADMISSION_POOL_FRAME 0x1000ULL

void AdmissionPoolAnalyzeFrames(const unsigned long long *Frames,
                                unsigned long long FrameCount,
                                ADMISSION_POOL_ATTEMPT *Attempt) {
  unsigned long long index, run_start = 0ULL, run_frames = 0ULL;
  if (Attempt == (void *)0) return;
  Attempt->ObtainedBytes = 0ULL;
  Attempt->LowestPhysical = Attempt->HighestPhysical = 0ULL;
  Attempt->LargestRunBytes = 0ULL;
  Attempt->Runs = Attempt->Misaligned = 0u;
  if (Frames == (void *)0 || FrameCount == 0ULL) return;
  Attempt->ObtainedBytes = FrameCount * ADMISSION_POOL_FRAME;
  for (index = 0ULL; index <= FrameCount; ++index) {
    /* A run ends at the array end or where the next frame is not adjacent. */
    if (index < FrameCount && run_frames != 0ULL &&
        Frames[index] == run_start + run_frames) {
      ++run_frames;
      continue;
    }
    if (run_frames != 0ULL) {
      unsigned long long base = run_start * ADMISSION_POOL_FRAME;
      unsigned long long bytes = run_frames * ADMISSION_POOL_FRAME;
      if (Attempt->Runs != 0xffffffffu) ++Attempt->Runs;
      if ((base & (ADMISSION_POOL_UAT_PAGE - 1ULL)) != 0ULL &&
          Attempt->Misaligned != 0xffffffffu)
        ++Attempt->Misaligned;
      if (bytes > Attempt->LargestRunBytes) Attempt->LargestRunBytes = bytes;
      if (Attempt->Runs == 1u || base < Attempt->LowestPhysical)
        Attempt->LowestPhysical = base;
      if (base + bytes > Attempt->HighestPhysical)
        Attempt->HighestPhysical = base + bytes;
    }
    if (index < FrameCount) {
      run_start = Frames[index];
      run_frames = 1ULL;
    }
  }
}

/* P1: heap sort, ascending, in place. */
void AdmissionPoolSortFrames(unsigned long long *Frames,
                             unsigned long long FrameCount) {
  unsigned long long start, end;
  if (Frames == (void *)0 || FrameCount < 2ULL) return;
  for (start = FrameCount / 2ULL; start-- > 0ULL;) {
    unsigned long long root = start;
    for (;;) {
      unsigned long long child = root * 2ULL + 1ULL, swap = root, value;
      if (child >= FrameCount) break;
      if (Frames[swap] < Frames[child]) swap = child;
      if (child + 1ULL < FrameCount && Frames[swap] < Frames[child + 1ULL])
        swap = child + 1ULL;
      if (swap == root) break;
      value = Frames[root];
      Frames[root] = Frames[swap];
      Frames[swap] = value;
      root = swap;
    }
  }
  for (end = FrameCount - 1ULL; end > 0ULL; --end) {
    unsigned long long root = 0ULL, value = Frames[0];
    Frames[0] = Frames[end];
    Frames[end] = value;
    for (;;) {
      unsigned long long child = root * 2ULL + 1ULL, swap = root;
      if (child >= end) break;
      if (Frames[swap] < Frames[child]) swap = child;
      if (child + 1ULL < end && Frames[swap] < Frames[child + 1ULL])
        swap = child + 1ULL;
      if (swap == root) break;
      value = Frames[root];
      Frames[root] = Frames[swap];
      Frames[swap] = value;
      root = swap;
    }
  }
}

unsigned long long AdmissionPoolCountGroups(const unsigned long long *Sorted,
                                            unsigned long long FrameCount,
                                            unsigned long long GroupFrames) {
  unsigned long long index = 0ULL, groups = 0ULL;
  if (Sorted == (void *)0 || GroupFrames == 0ULL ||
      (GroupFrames & (GroupFrames - 1ULL)) != 0ULL)
    return 0ULL;
  while (index < FrameCount) {
    const unsigned long long first = Sorted[index];
    unsigned long long run = 1ULL, next = index + 1ULL;
    /* An aligned frame followed by its GroupFrames - 1 successors; a frame
     * listed twice is passed over. */
    if ((first & (GroupFrames - 1ULL)) != 0ULL) {
      ++index;
      continue;
    }
    while (run < GroupFrames && next < FrameCount) {
      if (Sorted[next] == first + run) ++run;
      else if (Sorted[next] != first + run - 1ULL) break;
      ++next;
    }
    if (run == GroupFrames) ++groups;
    index = next;
  }
  return groups;
}
