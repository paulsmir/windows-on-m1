#include "apple_agx_g4_builder.h"
#include "apple_agx_g4_timestamp.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct { uint64_t identity, va; uint32_t bytes; } MAPPING;
static int resolve(void *opaque, uint64_t identity, uint64_t *va, uint32_t *bytes) {
  MAPPING *m = opaque;
  if (identity != m->identity) return 0;
  *va = m->va; *bytes = m->bytes; return 1;
}
static void check64(const unsigned char *p, uint64_t value) {
  for (unsigned i = 0; i < 8; ++i) assert(p[i] == (unsigned char)(value >> (8u * i)));
}
int main(void) {
  unsigned char frag[0x940], ta[0x600], compute[0x31c];
  APPLE_AGX_EXP208_RELOCATION_OBJECT objects[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT] = {0};
  MAPPING map = {7, 0x12340000, 0x100};
  APPLE_AGX_G4_USER_TIMESTAMP descriptor = {7, 8, 0x18, APPLE_AGX_G4_TIMESTAMP_RENDER};
  APPLE_AGX_G4_USER_TIMESTAMP_SLOT slot = {0};
  APPLE_AGX_G4_USER_TIMESTAMP_POINTERS pointers = {0};
  memset(frag, 0xa5, sizeof frag); memset(ta, 0xa5, sizeof ta);
  memset(compute, 0xa5, sizeof compute);
  objects[18].Data = frag; objects[18].Size = sizeof frag;
  objects[19].Data = ta; objects[19].Size = sizeof ta;
  assert(AppleAgxG4TimestampAcquire(&descriptor, resolve, &map, &slot, 9, &pointers));
  assert(AppleAgxG4PatchRenderTimestampPointers(&descriptor, &pointers, objects,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT));
  check64(ta + 0x5cc, 0x12340008); check64(ta + 0x5d4, 0x12340018);
  check64(frag + 0x930, 0x12340008); check64(frag + 0x938, 0x12340018);
  descriptor.Flags = APPLE_AGX_G4_TIMESTAMP_COMPUTE;
  assert(AppleAgxG4PatchComputeTimestampPointers(&descriptor, &pointers, compute, sizeof compute));
  check64(compute + 0x2c8, 0x12340008); check64(compute + 0x2d0, 0x12340018);
  descriptor.EndOffset = 0x100;
  assert(!AppleAgxG4PatchComputeTimestampPointers(&descriptor, &pointers, compute, sizeof compute));
  check64(compute + 0x2c8, 0x12340008); check64(compute + 0x2d0, 0x12340018);
  puts("G13/V13_5 timestamp pointer bytes: PASS");
  return 0;
}
