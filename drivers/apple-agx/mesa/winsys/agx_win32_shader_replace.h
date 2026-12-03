/* K48 transplant (diagnostic build only, APPLE_AGX_D3D12_SHADER_REPLACE_BUILD; the standing recipe never sets it,
 * tools/agx_diag_absent.py proves the markers absent from standing packages).
 *
 * After the compile of the D3D12 compute shader named by APPLE_AGX_D3D12_SHADER_REPLACE=<16 hex hash>:<path>, the
 * compiled part's code is swapped for the blob at <path> (built offline, never tracked: it contains another
 * vendor's binary). Everything else of our compile stays: the bindings, the push ranges that load uniforms
 * hw0..27 from the root tables, the workgroup size and shared memory. The blob's preamble fills the uniforms it
 * needs beyond those. This header is pure C (host tested by tests/test_agx_shader_replace.py).
 *
 * Blob: 32-byte header, little endian
 *   char magic[4] = "AGXR"; uint32 version = 1; uint32 preamble_offset; uint32 main_offset;
 *   uint32 nr_gprs; uint32 nr_preamble_gprs; uint32 push_count; uint32 code_size;   then code_size bytes of code.
 */
#ifndef AGX_WIN32_SHADER_REPLACE_H
#define AGX_WIN32_SHADER_REPLACE_H

#include <stdint.h>
#include <string.h>

#define AGX_WIN32_REPLACE_HEADER 32u
#define AGX_WIN32_REPLACE_MAX_CODE (256u * 1024u)

struct agx_win32_replace_blob {
  uint32_t preamble_offset, main_offset, nr_gprs, nr_preamble_gprs, push_count, code_size;
  const uint8_t *code;
};

/* the fields of agx_shader_info the swap writes (the Mesa glue copies them in and out) */
struct agx_win32_replace_info {
  uint32_t binary_size, main_offset, main_size, preamble_offset;
  uint32_t scratch_size, preamble_scratch_size;
  uint16_t push_count, nr_gprs, nr_preamble_gprs;
  uint16_t rodata_size_16;
  uint8_t has_preamble, texture_state_count, sampler_state_count;
};

enum agx_win32_replace_result {
  AGX_WIN32_REPLACE_OK = 1,
  AGX_WIN32_REPLACE_BAD_HEADER = 2,
  AGX_WIN32_REPLACE_BAD_LAYOUT = 3,
};

static inline uint32_t agx_win32_replace_u32(const uint8_t *p) {
  return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* 0 = refused (the caller keeps our compile) */
static inline int agx_win32_replace_parse(const uint8_t *data, size_t size, struct agx_win32_replace_blob *out) {
  if (!data || !out || size < AGX_WIN32_REPLACE_HEADER || memcmp(data, "AGXR", 4) || agx_win32_replace_u32(data + 4) != 1u)
    return AGX_WIN32_REPLACE_BAD_HEADER;
  out->preamble_offset = agx_win32_replace_u32(data + 8);
  out->main_offset = agx_win32_replace_u32(data + 12);
  out->nr_gprs = agx_win32_replace_u32(data + 16);
  out->nr_preamble_gprs = agx_win32_replace_u32(data + 20);
  out->push_count = agx_win32_replace_u32(data + 24);
  out->code_size = agx_win32_replace_u32(data + 28);
  out->code = data + AGX_WIN32_REPLACE_HEADER;
  if (out->code_size == 0 || out->code_size > AGX_WIN32_REPLACE_MAX_CODE || out->code_size != size - AGX_WIN32_REPLACE_HEADER)
    return AGX_WIN32_REPLACE_BAD_HEADER;
  /* preamble first, main after it, both inside the code, main 128-byte aligned like the compiler's layout;
   * register counts within the hardware's 256 halfregs, at least one preamble register (has_preamble) */
  if (out->preamble_offset >= out->main_offset || out->main_offset >= out->code_size || (out->main_offset & 127u) ||
      out->nr_gprs == 0 || out->nr_gprs > 256u || out->nr_preamble_gprs == 0 || out->nr_preamble_gprs > 256u ||
      out->push_count == 0 || out->push_count > 512u)
    return AGX_WIN32_REPLACE_BAD_LAYOUT;
  return AGX_WIN32_REPLACE_OK;
}

/* the swap of the info fields; the caller replaces the binary bytes with blob->code */
static inline void agx_win32_replace_apply(const struct agx_win32_replace_blob *blob, struct agx_win32_replace_info *info) {
  info->binary_size = blob->code_size;
  info->preamble_offset = blob->preamble_offset;
  info->main_offset = blob->main_offset;
  info->main_size = blob->code_size - blob->main_offset;
  info->has_preamble = 1;
  info->nr_gprs = (uint16_t)blob->nr_gprs;
  info->nr_preamble_gprs = (uint16_t)blob->nr_preamble_gprs;
  /* our push ranges keep loading hw0..; the blob's preamble writes past them */
  if (blob->push_count > info->push_count) info->push_count = (uint16_t)blob->push_count;
  info->rodata_size_16 = 0;          /* our constants lived in our binary */
  info->scratch_size = 0;
  info->preamble_scratch_size = 0;
  info->texture_state_count = 0;
  info->sampler_state_count = 0;
}

/* FNV-1a over the code: the receipt names the code that ran */
static inline uint32_t agx_win32_replace_fnv(const uint8_t *p, uint32_t n) {
  uint32_t h = 2166136261u;
  for (uint32_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
  return h;
}

/* "<16 hex>:<path>" -> hash and path (0 = malformed) */
static inline int agx_win32_replace_spec(const char *spec, unsigned long long *hash, const char **path) {
  unsigned long long h = 0;
  if (!spec) return 0;
  for (int i = 0; i < 16; ++i) {
    const char c = spec[i];
    const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    if (v < 0) return 0;
    h = h << 4 | (unsigned long long)v;
  }
  if (spec[16] != ':' || !spec[17]) return 0;
  *hash = h;
  *path = spec + 17;
  return 1;
}

/* Position-selective replace (traversal cut series), APPLE_AGX_D3D12_SHADER_REPLACE_POS="<p>/<period>": the normal
 * compile stays ours, the DDI compiles the shadow pipeline (the blob, as in gate mode) and binds it only for the
 * launches of that pipeline whose in-frame index (its launches since the last Present DDI call) modulo <period> is
 * <p>, the definition tools/agx_trav_gate.py positions() uses offline. 1 <= period <= 15 and p < period; anything else
 * is malformed (0, knob off). */
static inline int agx_win32_replace_pos_spec(const char *s, unsigned *pos, unsigned *period) {
  unsigned p = 0, n = 0;
  int dp = 0, dn = 0;
  if (!s) return 0;
  while (*s >= '0' && *s <= '9' && dp < 3) { p = p * 10u + (unsigned)(*s++ - '0'); ++dp; }
  if (!dp || *s != '/') return 0;
  ++s;
  while (*s >= '0' && *s <= '9' && dn < 3) { n = n * 10u + (unsigned)(*s++ - '0'); ++dn; }
  if (!dn || *s || n < 1u || n > 15u || p >= n) return 0;
  *pos = p;
  *period = n;
  return 1;
}

/* per-pipeline launch counter, zero-initialised (frame 0 = before the first present) */
struct agx_win32_replace_pos_state {
  long frame;
  unsigned count;
};

/* one launch of the pipeline while the present counter is <frame>: *index = its in-frame index; 1 = bind the shadow */
static inline int agx_win32_replace_pos_take(struct agx_win32_replace_pos_state *st, long frame, unsigned pos,
                                             unsigned period, unsigned *index) {
  if (st->frame != frame) {
    st->frame = frame;
    st->count = 0;
  }
  *index = st->count++;
  return period && *index % period == pos;
}

#endif
