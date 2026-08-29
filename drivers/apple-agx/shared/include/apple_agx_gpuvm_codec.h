#ifndef APPLE_AGX_GPUVM_CODEC_H
#define APPLE_AGX_GPUVM_CODEC_H

#include "apple_agx_uat.h"

typedef enum _APPLE_AGX_GPUVM_FOLD_RESULT {
  AppleAgxGpuVmFoldResultOk = 0,
  AppleAgxGpuVmFoldResultInvalidArgument,
  AppleAgxGpuVmFoldResultInvalidEntry,
  AppleAgxGpuVmFoldResultMixedValidity,
  AppleAgxGpuVmFoldResultMisaligned,
  AppleAgxGpuVmFoldResultNonContiguous,
  AppleAgxGpuVmFoldResultProtectionMismatch,
  AppleAgxGpuVmFoldResultUnsupportedRange,
} APPLE_AGX_GPUVM_FOLD_RESULT;

typedef enum _APPLE_AGX_GPUVM_FOLD_ACTION {
  AppleAgxGpuVmFoldInvalid = 0,
  AppleAgxGpuVmFoldMap,
  AppleAgxGpuVmFoldUnmap,
} APPLE_AGX_GPUVM_FOLD_ACTION;

/*
 * A normalized Windows logical PTE. Protection has already passed the
 * Windows-facing protection/cache policy and names the exact AGX leaf policy.
 */
typedef struct _APPLE_AGX_GPUVM_LOGICAL_PTE {
  unsigned char Valid;
  unsigned long long PhysicalAddress;
  APPLE_AGX_UAT_PROTECTION Protection;
} APPLE_AGX_GPUVM_LOGICAL_PTE;

typedef struct _APPLE_AGX_GPUVM_FOLD_PLAN {
  APPLE_AGX_GPUVM_FOLD_ACTION Action;
  struct {
    unsigned long long VirtualAddress;
    unsigned long long PhysicalAddress;
    unsigned long long Length;
    APPLE_AGX_UAT_PROTECTION Protection;
  } Range;
} APPLE_AGX_GPUVM_FOLD_PLAN;

/*
 * Fold four ordered 4 KiB logical PTEs into the one 16 KiB leaf that M1 UAT
 * can actually represent. The output is always cleared on failure.
 */
APPLE_AGX_GPUVM_FOLD_RESULT AppleAgxGpuVmFoldLogicalQuartet(
    unsigned int Context, unsigned long long VirtualAddress,
    const APPLE_AGX_GPUVM_LOGICAL_PTE Entries[4],
    APPLE_AGX_GPUVM_FOLD_PLAN *Plan);

#endif /* APPLE_AGX_GPUVM_CODEC_H */
