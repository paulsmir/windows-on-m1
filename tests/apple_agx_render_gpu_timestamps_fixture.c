#include "apple_agx_g4_timestamp.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef struct { uint64_t identity, va; uint32_t bytes; int mapped; } MAPPING;
static int resolve(void *opaque, uint64_t identity, uint64_t *va, uint32_t *bytes) {
  MAPPING *m = opaque;
  if (!m->mapped || identity != m->identity) return 0;
  *va = m->va; *bytes = m->bytes; return 1;
}
int main(void) {
  MAPPING m = {7, 0x100000, 64, 1};
  APPLE_AGX_G4_USER_TIMESTAMP d = {7, 8, 16, APPLE_AGX_G4_TIMESTAMP_RENDER};
  APPLE_AGX_G4_USER_TIMESTAMP_SLOT slot = {0};
  APPLE_AGX_G4_USER_TIMESTAMP_POINTERS p = {0};
  assert(AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 12, &p));
  assert(p.Start == 0x100008 && p.End == 0x100010);
  assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 13, &p));
  assert(!AppleAgxG4TimestampRetire(&slot, 13));
  assert(AppleAgxG4TimestampRetire(&slot, 12));
  d.AllocationIdentity = 0; assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 14, &p));
  d.AllocationIdentity = 7; d.StartOffset = 9; assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 14, &p));
  d.StartOffset = 8; d.EndOffset = 64; assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 14, &p));
  d.EndOffset = 16; m.mapped = 0; assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 14, &p));
  m.mapped = 1; d.Flags = 0x80; assert(!AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 14, &p));
  d.Flags = APPLE_AGX_G4_TIMESTAMP_COMPUTE; assert(AppleAgxG4TimestampAcquire(&d, resolve, &m, &slot, 15, &p));
  assert(AppleAgxG4TimestampRetire(&slot, 15));
  puts("gpu timestamp descriptor: 12 checks passed");
  return 0;
}
