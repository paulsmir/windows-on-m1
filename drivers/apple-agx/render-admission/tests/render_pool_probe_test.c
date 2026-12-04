#include "render_pool_probe.h"

#include <assert.h>

static void test_one_aligned_run(void) {
  unsigned long long frames[8];
  ADMISSION_POOL_ATTEMPT a = {0};
  for (unsigned i = 0; i < 8; ++i) frames[i] = 0x9d0000ULL + i;
  AdmissionPoolAnalyzeFrames(frames, 8, &a);
  assert(a.ObtainedBytes == 0x8000ULL && a.Runs == 1u && a.Misaligned == 0u);
  assert(a.LowestPhysical == 0x9d0000000ULL &&
         a.HighestPhysical == 0x9d0008000ULL &&
         a.LargestRunBytes == 0x8000ULL);
}

static void test_runs_split_and_alignment(void) {
  /* Two 16 KiB-aligned 8 KiB runs out of order, then a misaligned run. */
  unsigned long long frames[] = {0x204ULL, 0x205ULL, 0x100ULL, 0x101ULL,
                                 0x301ULL, 0x302ULL, 0x303ULL};
  ADMISSION_POOL_ATTEMPT a = {0};
  AdmissionPoolAnalyzeFrames(frames, 7, &a);
  assert(a.Runs == 3u && a.Misaligned == 1u);
  assert(a.LowestPhysical == 0x100000ULL && a.HighestPhysical == 0x304000ULL);
  assert(a.LargestRunBytes == 0x3000ULL && a.ObtainedBytes == 0x7000ULL);
}

static void test_empty_keeps_request(void) {
  ADMISSION_POOL_ATTEMPT a = {0};
  a.RequestedBytes = 0x40000000ULL;
  a.SkipBytes = 0x200000ULL;
  a.Runs = 9u;
  AdmissionPoolAnalyzeFrames((void *)0, 0, &a);
  assert(a.RequestedBytes == 0x40000000ULL && a.SkipBytes == 0x200000ULL);
  assert(a.ObtainedBytes == 0ULL && a.Runs == 0u && a.Misaligned == 0u);
}

/* P1: groups are found whatever the list order; a group needs all its
 * frames and an aligned base. */
static void test_groups_in_any_order(void) {
  /* 0x100..0x103 scattered (one 16 KiB group), 0x205..0x208 adjacent but not
   * aligned (no group), 0x300..0x302 aligned but short (no group). */
  unsigned long long frames[] = {0x103ULL, 0x207ULL, 0x100ULL, 0x302ULL,
                                 0x205ULL, 0x102ULL, 0x300ULL, 0x208ULL,
                                 0x101ULL, 0x206ULL, 0x301ULL};
  unsigned long long i;
  AdmissionPoolSortFrames(frames, 11);
  for (i = 1; i < 11; ++i) assert(frames[i - 1] < frames[i]);
  assert(AdmissionPoolCountGroups(frames, 11, 4) == 1ULL);
  assert(AdmissionPoolCountGroups(frames, 11, 16) == 0ULL);
}

static void test_groups_descending_slab(void) {
  /* 512 frames of one aligned 2 MiB run listed backwards: the in-order test
   * of the old probe finds nothing, the set test finds all of it. */
  unsigned long long frames[512], i;
  for (i = 0; i < 512; ++i) frames[i] = 0x80000ULL + 511ULL - i;
  AdmissionPoolSortFrames(frames, 512);
  assert(frames[0] == 0x80000ULL && frames[511] == 0x801ffULL);
  assert(AdmissionPoolCountGroups(frames, 512, 4) == 128ULL);
  assert(AdmissionPoolCountGroups(frames, 512, 16) == 32ULL);
  /* one frame missing: its 16 KiB group and its 64 KiB group are lost */
  frames[37] = 0x90000ULL;
  AdmissionPoolSortFrames(frames, 512);
  assert(AdmissionPoolCountGroups(frames, 512, 4) == 127ULL);
  assert(AdmissionPoolCountGroups(frames, 512, 16) == 31ULL);
}

static void test_groups_reject_bad_input(void) {
  unsigned long long frames[] = {0x100ULL, 0x100ULL, 0x101ULL, 0x102ULL, 0x103ULL};
  AdmissionPoolSortFrames((void *)0, 5);
  AdmissionPoolSortFrames(frames, 5);
  assert(AdmissionPoolCountGroups(frames, 5, 4) == 1ULL); /* a duplicate counts once */
  assert(AdmissionPoolCountGroups(frames + 1, 4, 4) == 1ULL);
  assert(AdmissionPoolCountGroups(frames + 1, 4, 3) == 0ULL);
  assert(AdmissionPoolCountGroups(frames + 1, 4, 0) == 0ULL);
  assert(AdmissionPoolCountGroups((void *)0, 4, 4) == 0ULL);
  assert(AdmissionPoolCountGroups(frames + 1, 3, 4) == 0ULL);
}

int main(void) {
  test_groups_in_any_order();
  test_groups_descending_slab();
  test_groups_reject_bad_input();
  test_one_aligned_run();
  test_runs_split_and_alignment();
  test_empty_keeps_request();
  return 0;
}
