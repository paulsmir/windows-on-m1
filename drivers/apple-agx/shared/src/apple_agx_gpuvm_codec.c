#include "apple_agx_gpuvm_codec.h"

#include <string.h>

#define APPLE_AGX_GPUVM_LOGICAL_PAGE_SIZE 0x1000ULL
#define APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE 0x4000ULL

static APPLE_AGX_GPUVM_FOLD_RESULT AppleAgxGpuVmTranslateRangeResult(
    APPLE_AGX_UAT_RESULT Result) {
  if (Result == AppleAgxUatResultMisaligned) {
    return AppleAgxGpuVmFoldResultMisaligned;
  }
  return Result == AppleAgxUatResultOk
             ? AppleAgxGpuVmFoldResultOk
             : AppleAgxGpuVmFoldResultUnsupportedRange;
}

APPLE_AGX_GPUVM_FOLD_RESULT AppleAgxGpuVmFoldLogicalQuartet(
    unsigned int Context, unsigned long long VirtualAddress,
    const APPLE_AGX_GPUVM_LOGICAL_PTE Entries[4],
    APPLE_AGX_GPUVM_FOLD_PLAN *Plan) {
  APPLE_AGX_UAT_HALF ignored_half;
  APPLE_AGX_UAT_RESULT range_result;
  unsigned int index;
  unsigned int valid_count = 0u;

  if (Plan == 0) {
    return AppleAgxGpuVmFoldResultInvalidArgument;
  }
  memset(Plan, 0, sizeof(*Plan));
  if (Entries == 0) {
    return AppleAgxGpuVmFoldResultInvalidArgument;
  }

  for (index = 0u; index < 4u; ++index) {
    if (Entries[index].Valid > 1u) {
      return AppleAgxGpuVmFoldResultInvalidEntry;
    }
    if (Entries[index].Valid != 0u) {
      ++valid_count;
    }
  }

  if (valid_count != 0u && valid_count != 4u) {
    return AppleAgxGpuVmFoldResultMixedValidity;
  }

  if (valid_count == 0u) {
    for (index = 0u; index < 4u; ++index) {
      if (Entries[index].PhysicalAddress != 0ULL ||
          Entries[index].Protection != 0) {
        return AppleAgxGpuVmFoldResultInvalidEntry;
      }
    }
    range_result = AppleAgxUatValidateRange(
        Context, VirtualAddress, 0ULL, APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE,
        AppleAgxUatGpuSharedReadWrite, &ignored_half);
    if (range_result != AppleAgxUatResultOk) {
      return AppleAgxGpuVmTranslateRangeResult(range_result);
    }
    Plan->Action = AppleAgxGpuVmFoldUnmap;
    Plan->Range.VirtualAddress = VirtualAddress;
    Plan->Range.Length = APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE;
    return AppleAgxGpuVmFoldResultOk;
  }

  if ((Entries[0].PhysicalAddress &
       (APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE - 1ULL)) != 0ULL) {
    return AppleAgxGpuVmFoldResultMisaligned;
  }
  for (index = 1u; index < 4u; ++index) {
    if (Entries[index].PhysicalAddress !=
        Entries[0].PhysicalAddress + index * APPLE_AGX_GPUVM_LOGICAL_PAGE_SIZE) {
      return AppleAgxGpuVmFoldResultNonContiguous;
    }
    if (Entries[index].Protection != Entries[0].Protection) {
      return AppleAgxGpuVmFoldResultProtectionMismatch;
    }
  }

  range_result = AppleAgxUatValidateRange(
      Context, VirtualAddress, Entries[0].PhysicalAddress,
      APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE, Entries[0].Protection,
      &ignored_half);
  if (range_result != AppleAgxUatResultOk) {
    return AppleAgxGpuVmTranslateRangeResult(range_result);
  }

  Plan->Action = AppleAgxGpuVmFoldMap;
  Plan->Range.VirtualAddress = VirtualAddress;
  Plan->Range.PhysicalAddress = Entries[0].PhysicalAddress;
  Plan->Range.Length = APPLE_AGX_GPUVM_HARDWARE_PAGE_SIZE;
  Plan->Range.Protection = Entries[0].Protection;
  return AppleAgxGpuVmFoldResultOk;
}
