/* B19 conformance set (apple_agx_g4_submit.h APPLE_AGX_G4_RENDER_CONF_*): the per-process selection.
 * APPLE_AGX_D3D12_CONFORMANCE = a hex mask of the four items, 1 C2 tpc_size, 2 C3 vtx unk_f0, 4 C5 unk_290,
 * 8 C6 aux_fb size; absent, empty, non-hex or above 0xf = none (fail closed). Pure C: the parser is host-tested.
 * Standalone (no shared include path needed): AGX_WIN32_CONF_SHIFT/MASK equal APPLE_AGX_G4_RENDER_CONF_*, checked at
 * compile time in agx_win32_gpuva_batch.c, which sees both. */
#ifndef AGX_WIN32_CONFORMANCE_H
#define AGX_WIN32_CONFORMANCE_H
#include <stdlib.h>

#define AGX_WIN32_CONF_SHIFT 24u
#define AGX_WIN32_CONF_MASK (0xfu << AGX_WIN32_CONF_SHIFT)

static inline unsigned agx_win32_conformance_parse(const char *s) {
  unsigned v = 0u;
  int n = 0;
  if (!s) return 0u;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
  for (; *s; ++s, ++n) {
    unsigned d;
    if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
    else if (*s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
    else if (*s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
    else return 0u;
    if (n >= 2) return 0u;
    v = v * 16u + d;
  }
  if (!n || v > 0xfu) return 0u;
  return v << AGX_WIN32_CONF_SHIFT;   /* APPLE_AGX_G4_RENDER_CONF_* */
}

/* process-wide, read once */
static inline unsigned agx_win32_conformance_flags(void) {
  static int read = 0;
  static unsigned flags = 0u;
  if (!read) {
#ifdef _MSC_VER
    /* MSVC /W4 /WX /sdl: getenv is C4996 in the C++ TU (B19C build 3010 failed on it); _dupenv_s needs no windows.h */
    char *value = NULL;
    size_t length = 0;
    if (_dupenv_s(&value, &length, "APPLE_AGX_D3D12_CONFORMANCE") == 0 && value) {
      flags = agx_win32_conformance_parse(value) & AGX_WIN32_CONF_MASK;
      free(value);
    }
#else
    flags = agx_win32_conformance_parse(getenv("APPLE_AGX_D3D12_CONFORMANCE")) & AGX_WIN32_CONF_MASK;
#endif
    read = 1;
  }
  return flags;
}
#endif
