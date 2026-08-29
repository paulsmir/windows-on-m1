#include "apple_agx_render_template.h"

#include <assert.h>
#include <stdlib.h>

static APPLE_AGX_U64 fnv1a64(const unsigned char *bytes,
                             APPLE_AGX_U32 byteCount) {
  APPLE_AGX_U64 hash = 0xcbf29ce484222325ULL;
  APPLE_AGX_U32 index;

  for (index = 0u; index < byteCount; ++index) {
    hash ^= bytes[index];
    hash *= 0x100000001b3ULL;
  }
  return hash;
}

int main(void) {
  APPLE_AGX_U32 bytes = AppleAgxRenderTemplateBytes();
  unsigned char *arena = (unsigned char *)malloc(bytes);
  APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;

  assert(bytes == 5799936u);
  assert(arena != NULL);
  assert(!AppleAgxRenderTemplateMaterialize(arena, bytes - 1u, &roots));
  assert(AppleAgxRenderTemplateMaterialize(arena, bytes, &roots));
  assert(roots.Ta[0] == 0x1503880000ULL);
  assert(roots.Ta[1] == 0x1503898000ULL);
  assert(roots.D3[0] == 0x1503870000ULL);
  assert(roots.D3[1] == 0x1503890000ULL);
  assert(fnv1a64(arena, bytes) == 0x20db8e26b2f418bcULL);
  free(arena);
  return 0;
}
