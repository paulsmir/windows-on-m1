#include "render_pool_relaxed.h"

static void AdmissionPoolRelaxedSift(unsigned long long *a, unsigned long long start, unsigned long long end) {
  unsigned long long root = start;
  while (2ULL * root + 1ULL <= end) {
    unsigned long long child = 2ULL * root + 1ULL, swap = root;
    if (a[swap] < a[child]) swap = child;
    if (child + 1ULL <= end && a[swap] < a[child + 1ULL]) swap = child + 1ULL;
    if (swap == root) return;
    {
      unsigned long long t = a[root];
      a[root] = a[swap];
      a[swap] = t;
    }
    root = swap;
  }
}

void AdmissionPoolRelaxedSort(unsigned long long *Frames, unsigned long long Count) {
  unsigned long long start, end;
  if (Frames == 0 || Count < 2ULL) return;
  start = (Count - 2ULL) / 2ULL + 1ULL;
  while (start > 0ULL) {
    --start;
    AdmissionPoolRelaxedSift(Frames, start, Count - 1ULL);
  }
  end = Count - 1ULL;
  while (end > 0ULL) {
    unsigned long long t = Frames[end];
    Frames[end] = Frames[0];
    Frames[0] = t;
    --end;
    AdmissionPoolRelaxedSift(Frames, 0ULL, end);
  }
}

ADMISSION_POOL_RELAXED_STATUS AdmissionPoolRelaxedGroup(unsigned long long *Frames, unsigned long long Count, unsigned int Need,
                                                        unsigned long long *RunFirst, unsigned long long *Waste) {
  const unsigned long long g = ADMISSION_POOL_RELAXED_GROUP_FRAMES;
  unsigned long long i, found = 0ULL;
  if (Waste != 0) *Waste = Count;
  if (Frames == 0 || RunFirst == 0 || Waste == 0 || Need == 0u || Count < g * (unsigned long long)Need)
    return AdmissionPoolRelaxedInvalid;
  AdmissionPoolRelaxedSort(Frames, Count);
  for (i = 1ULL; i < Count; ++i)
    if (Frames[i] == Frames[i - 1ULL]) return AdmissionPoolRelaxedDuplicate;
  /* First pass: count, so a short MDL writes nothing. A block starts at a frame that is a multiple of 16 and is followed, in the
   * sorted array, by the next 15 consecutive frames; after a block the scan resumes past it (blocks are disjoint by construction). */
  for (i = 0ULL; i + g <= Count && found < Need;) {
    if ((Frames[i] % g) == 0ULL && Frames[i + g - 1ULL] == Frames[i] + g - 1ULL) {
      ++found;
      i += g;   /* sorted and duplicate-free: the 16 slots hold exactly Frames[i] .. Frames[i] + 15 */
    } else {
      ++i;
    }
  }
  if (found < Need) return AdmissionPoolRelaxedShort;
  found = 0ULL;
  for (i = 0ULL; i + g <= Count && found < Need;) {
    if ((Frames[i] % g) == 0ULL && Frames[i + g - 1ULL] == Frames[i] + g - 1ULL) {
      RunFirst[found++] = Frames[i];
      i += g;
    } else {
      ++i;
    }
  }
  *Waste = Count - g * (unsigned long long)Need;
  return AdmissionPoolRelaxedOk;
}

int AdmissionPoolRelaxedBlockPositions(const unsigned long long *Frames, unsigned long long Count, unsigned long long First,
                                       unsigned int *Positions) {
  const unsigned long long g = ADMISSION_POOL_RELAXED_GROUP_FRAMES;
  unsigned long long i, d;
  unsigned int seen = 0u, found = 0u;
  if (Frames == 0 || Positions == 0 || (First % g) != 0ULL) return 0;
  for (i = 0ULL; i < Count; ++i) {
    if (Frames[i] < First) continue;
    d = Frames[i] - First;
    if (d >= g) continue;
    if ((seen & (1u << d)) != 0u) return 0;   /* a frame twice: a corrupt list */
    seen |= 1u << d;
    if (found >= g) return 0;
    Positions[found++] = (unsigned int)i;
  }
  return found == g ? 1 : 0;
}
