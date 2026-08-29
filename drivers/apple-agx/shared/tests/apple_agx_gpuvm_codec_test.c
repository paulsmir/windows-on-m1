#include "apple_agx_gpuvm_codec.h"

#include <assert.h>
#include <string.h>

#define PAGE_4K 0x1000ULL
#define PAGE_16K 0x4000ULL

static void fill_valid_quartet(APPLE_AGX_GPUVM_LOGICAL_PTE entries[4],
                               unsigned long long physical,
                               APPLE_AGX_UAT_PROTECTION protection) {
  unsigned int index;
  memset(entries, 0, sizeof(*entries) * 4u);
  for (index = 0u; index < 4u; ++index) {
    entries[index].Valid = 1u;
    entries[index].PhysicalAddress = physical + index * PAGE_4K;
    entries[index].Protection = protection;
  }
}

static void test_contiguous_quartet_folds_to_one_uat_leaf(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  fill_valid_quartet(entries, 0x20000000ULL,
                     AppleAgxUatGpuSharedReadWrite);

  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600010000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultOk);
  assert(plan.Action == AppleAgxGpuVmFoldMap);
  assert(plan.Range.VirtualAddress == 0x1600010000ULL);
  assert(plan.Range.PhysicalAddress == 0x20000000ULL);
  assert(plan.Range.Length == PAGE_16K);
  assert(plan.Range.Protection == AppleAgxUatGpuSharedReadWrite);
}

static void test_all_invalid_quartet_folds_to_exact_unmap(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  memset(entries, 0, sizeof(entries));

  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600014000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultOk);
  assert(plan.Action == AppleAgxGpuVmFoldUnmap);
  assert(plan.Range.VirtualAddress == 0x1600014000ULL);
  assert(plan.Range.PhysicalAddress == 0ULL);
  assert(plan.Range.Length == PAGE_16K);
}

static void test_invalid_entries_must_be_canonical_zero(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  unsigned int index;

  for (index = 0u; index < 4u; ++index) {
    memset(entries, 0, sizeof(entries));
    entries[index].PhysicalAddress = PAGE_4K;
    memset(&plan, 0xa5, sizeof(plan));
    assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600014000ULL, entries,
                                          &plan) ==
           AppleAgxGpuVmFoldResultInvalidEntry);
    assert(plan.Action == AppleAgxGpuVmFoldInvalid);
    assert(plan.Range.VirtualAddress == 0ULL);
    assert(plan.Range.PhysicalAddress == 0ULL);
    assert(plan.Range.Length == 0ULL);
  }
}

static void test_every_mixed_validity_mask_is_rejected(void) {
  unsigned int mask;
  for (mask = 1u; mask < 15u; ++mask) {
    APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
    APPLE_AGX_GPUVM_FOLD_PLAN plan;
    unsigned int index;
    fill_valid_quartet(entries, 0x24000000ULL,
                       AppleAgxUatGpuSharedReadOnly);
    for (index = 0u; index < 4u; ++index) {
      entries[index].Valid = (unsigned char)((mask >> index) & 1u);
    }
    assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600018000ULL, entries,
                                          &plan) ==
           AppleAgxGpuVmFoldResultMixedValidity);
  }
}

static void test_nonrepresentable_physical_layout_is_rejected(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  unsigned int index;

  fill_valid_quartet(entries, 0x28001000ULL,
                     AppleAgxUatGpuSharedReadWrite);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x160001c000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultMisaligned);

  for (index = 1u; index < 4u; ++index) {
    fill_valid_quartet(entries, 0x28000000ULL,
                       AppleAgxUatGpuSharedReadWrite);
    entries[index].PhysicalAddress += PAGE_4K;
    assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x160001c000ULL, entries,
                                          &plan) ==
           AppleAgxGpuVmFoldResultNonContiguous);
  }
}

static void test_mismatched_protection_is_rejected(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  unsigned int index;
  for (index = 1u; index < 4u; ++index) {
    fill_valid_quartet(entries, 0x2c000000ULL,
                       AppleAgxUatGpuSharedReadOnly);
    entries[index].Protection = AppleAgxUatGpuSharedReadWrite;
    assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600020000ULL, entries,
                                          &plan) ==
           AppleAgxGpuVmFoldResultProtectionMismatch);
  }
}

static void test_invalid_arguments_and_unrepresentable_ranges_fail_closed(void) {
  APPLE_AGX_GPUVM_LOGICAL_PTE entries[4];
  APPLE_AGX_GPUVM_FOLD_PLAN plan;
  fill_valid_quartet(entries, 0x30000000ULL,
                     AppleAgxUatGpuSharedReadWrite);

  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600024000ULL, 0, &plan) ==
         AppleAgxGpuVmFoldResultInvalidArgument);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600024000ULL, entries, 0) ==
         AppleAgxGpuVmFoldResultInvalidArgument);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600025000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultMisaligned);
  assert(plan.Action == AppleAgxGpuVmFoldInvalid);
  assert(plan.Range.Length == 0ULL);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x0000010000000000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultUnsupportedRange);

  fill_valid_quartet(entries, (1ULL << 40) - PAGE_16K,
                     AppleAgxUatGpuSharedReadWrite);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600028000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultOk);
  fill_valid_quartet(entries, (1ULL << 40),
                     AppleAgxUatGpuSharedReadWrite);
  assert(AppleAgxGpuVmFoldLogicalQuartet(3u, 0x1600028000ULL, entries,
                                        &plan) ==
         AppleAgxGpuVmFoldResultUnsupportedRange);
}

int main(void) {
  test_contiguous_quartet_folds_to_one_uat_leaf();
  test_all_invalid_quartet_folds_to_exact_unmap();
  test_invalid_entries_must_be_canonical_zero();
  test_every_mixed_validity_mask_is_rejected();
  test_nonrepresentable_physical_layout_is_rejected();
  test_mismatched_protection_is_rejected();
  test_invalid_arguments_and_unrepresentable_ranges_fail_closed();
  return 0;
}
