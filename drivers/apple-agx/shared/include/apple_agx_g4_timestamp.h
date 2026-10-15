#ifndef APPLE_AGX_G4_TIMESTAMP_H
#define APPLE_AGX_G4_TIMESTAMP_H

#include <stdint.h>

/* Private v6 descriptor. AllocationIdentity is an opaque KMD allocation
 * identity, never a user supplied GPU VA. The resolver must prove both the
 * identity and a writable mapping in the submitting process. */
#define APPLE_AGX_G4_TIMESTAMP_RENDER 1u
#define APPLE_AGX_G4_TIMESTAMP_COMPUTE 2u
typedef struct {
  uint64_t AllocationIdentity;
  uint32_t StartOffset, EndOffset;
  uint32_t Flags;
} APPLE_AGX_G4_USER_TIMESTAMP;

typedef struct { uint64_t Start, End; } APPLE_AGX_G4_USER_TIMESTAMP_POINTERS;
typedef struct { uint64_t Identity, Fence; } APPLE_AGX_G4_USER_TIMESTAMP_SLOT;
typedef int (*APPLE_AGX_G4_TIMESTAMP_RESOLVE)(void *Context,
    uint64_t Identity, uint64_t *GpuVa, uint32_t *Bytes);

/* Caller serializes acquisition, retirement, and mapping teardown. It keeps
 * the allocation mapped until the exact fence retires, including on reset. */
static inline int AppleAgxG4TimestampAcquire(
    const APPLE_AGX_G4_USER_TIMESTAMP *descriptor,
    APPLE_AGX_G4_TIMESTAMP_RESOLVE resolve, void *context,
    APPLE_AGX_G4_USER_TIMESTAMP_SLOT *slot, uint64_t fence,
    APPLE_AGX_G4_USER_TIMESTAMP_POINTERS *pointers) {
  uint64_t va = 0;
  uint32_t bytes = 0;
  if (!descriptor || !resolve || !slot || !pointers || !fence ||
      !descriptor->AllocationIdentity || slot->Fence ||
      (descriptor->Flags != APPLE_AGX_G4_TIMESTAMP_RENDER &&
       descriptor->Flags != APPLE_AGX_G4_TIMESTAMP_COMPUTE) ||
      (descriptor->StartOffset & 7u) || (descriptor->EndOffset & 7u) ||
      descriptor->StartOffset == descriptor->EndOffset ||
      !resolve(context, descriptor->AllocationIdentity, &va, &bytes) ||
      va < 0x10000u || va >= (1ULL << 39) ||
      bytes > (1ULL << 39) - va ||
      descriptor->StartOffset > bytes || bytes - descriptor->StartOffset < 8u ||
      descriptor->EndOffset > bytes || bytes - descriptor->EndOffset < 8u)
    return 0;
  pointers->Start = va + descriptor->StartOffset;
  pointers->End = va + descriptor->EndOffset;
  slot->Identity = descriptor->AllocationIdentity;
  slot->Fence = fence;
  return 1;
}

static inline int AppleAgxG4TimestampRetire(
    APPLE_AGX_G4_USER_TIMESTAMP_SLOT *slot, uint64_t fence) {
  if (!slot || !fence || slot->Fence != fence) return 0;
  slot->Fence = 0;
  slot->Identity = 0;
  return 1;
}

/* J313 G13/V13_5 user pointer offsets and required timestamp micro-ops
 * have not been established in this repository. Keep firmware writes off. */
#ifndef APPLE_AGX_G4_J313_USER_TIMESTAMP_FW_WRITE
#define APPLE_AGX_G4_J313_USER_TIMESTAMP_FW_WRITE 0
#endif

#endif
