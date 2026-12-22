/* In-run comparison of shader variants (diagnostic build only, APPLE_AGX_D3D12_SHADER_REPLACE_BUILD; off unless
 * APPLE_AGX_D3D12_AB_LIST names a list file).
 *
 * One process compiles several binaries of one compute kernel at pipeline creation and binds one of them per
 * application frame, in a fixed balanced order, so neighbouring frames (nearly the same scene, clock and temperature)
 * hold different variants. Pure C, host tested by tests/test_agx_shader_ab.py.
 *
 * List file: one line per variant, "<16 hex hash> <index> <path>"; '#' starts a comment line. Index 0 is the driver's
 * own compile and has the path "-". The indices of a kernel are 0..n-1 in order, its lines are contiguous and n is
 * even (2..8), because the order below is balanced only for an even count. Anything else refuses the whole list.
 *
 * Order (Williams design): row r of a block is w + r (mod n), w = 0, 1, n-1, 2, n-2, ... Within n rows every variant
 * follows every other one exactly once. Row r + n/2 is row r reversed, so the rows run in pairs (r, r + n/2): each
 * pair of blocks is a palindrome and a linear drift cancels inside it. The period is n * n frames.
 */
#ifndef AGX_WIN32_SHADER_AB_H
#define AGX_WIN32_SHADER_AB_H

#include <stddef.h>
#include <string.h>

#define AGX_AB_KERNELS 4u
#define AGX_AB_VARIANTS 8u
#define AGX_AB_PATH 260u

struct agx_ab_kernel {
  unsigned long long hash;
  unsigned count;
  char path[AGX_AB_VARIANTS][AGX_AB_PATH];
};
struct agx_ab_list {
  unsigned kernels;
  struct agx_ab_kernel k[AGX_AB_KERNELS];
};

/* the variant of <frame> for a kernel with n (even) variants */
static inline unsigned agx_ab_variant(unsigned n, unsigned long frame) {
  if (n < 2u || n > AGX_AB_VARIANTS || (n & 1u)) return 0u;
  const unsigned j = (unsigned)(frame % n);
  const unsigned long block = frame / n;
  const unsigned pair = (unsigned)((block / 2u) % (n / 2u));
  const unsigned row = pair + ((block & 1u) ? n / 2u : 0u);
  const unsigned w = j == 0u ? 0u : (j & 1u) ? (j + 1u) / 2u : n - j / 2u;
  return (w + row) % n;
}

/* the ETW Dispatch Split word: bits 0..7 the split mode as before, 8..15 variant + 1 (0 = not a tested kernel),
 * 16..31 the low bits of the frame number */
static inline unsigned agx_ab_word(unsigned split, unsigned variant_plus1, unsigned long frame) {
  return (split & 0xffu) | (variant_plus1 & 0xffu) << 8 | ((unsigned)frame & 0xffffu) << 16;
}

static inline int agx_ab_hex(char c) {
  return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static inline int agx_ab_parse_lines(const char *text, size_t size, struct agx_ab_list *list) {
  size_t at = 0;
  while (at < size) {
    size_t end = at;
    while (end < size && text[end] != '\n') ++end;
    size_t stop = end;
    while (stop > at && (text[stop - 1] == '\r' || text[stop - 1] == ' ')) --stop;
    const char *line = text + at;
    const size_t n = stop - at;
    at = end + 1;
    if (!n || line[0] == '#') continue;
    unsigned long long hash = 0;
    if (n < 20u) return 0; /* hash, space, digit, space, one path character */
    for (unsigned i = 0; i < 16u; ++i) {
      const int v = agx_ab_hex(line[i]);
      if (v < 0) return 0;
      hash = hash << 4 | (unsigned long long)v;
    }
    if (line[16] != ' ' || line[17] < '0' || line[17] >= (char)('0' + AGX_AB_VARIANTS) || line[18] != ' ') return 0;
    const unsigned index = (unsigned)(line[17] - '0');
    const size_t bytes = n - 19u;
    if (bytes >= AGX_AB_PATH) return 0;
    if (index == 0u) {
      if (bytes != 1u || line[19] != '-' || list->kernels == AGX_AB_KERNELS) return 0;
      for (unsigned i = 0; i < list->kernels; ++i)
        if ((unsigned)list->k[i].hash == (unsigned)hash) return 0; /* the DDI knows a kernel by its low 32 bits */
      list->k[list->kernels++].hash = hash;
    }
    if (!list->kernels) return 0;
    struct agx_ab_kernel *k = &list->k[list->kernels - 1u];
    if (k->hash != hash || k->count != index || (index && line[19] == '-')) return 0;
    memcpy(k->path[index], line + 19, bytes);
    k->path[index][bytes] = 0;
    k->count = index + 1u;
  }
  if (!list->kernels) return 0;
  for (unsigned i = 0; i < list->kernels; ++i)
    if (list->k[i].count < 2u || (list->k[i].count & 1u)) return 0;
  return 1;
}

/* 1 = taken; 0 = refused (list->kernels is 0 then) */
static inline int agx_ab_parse(const char *text, size_t size, struct agx_ab_list *list) {
  memset(list, 0, sizeof(*list));
  if (agx_ab_parse_lines(text, size, list)) return 1;
  memset(list, 0, sizeof(*list));
  return 0;
}

/* gate pass (APPLE_AGX_D3D12_AB_GATE=<first>:<step>:<dir>): the launch with the 1-based number <seq> gates variant
 * 1 + (seq - first) / step; 0 = this launch gates nothing. With step = launches per frame, every variant is gated at
 * the same in-frame position. */
static inline unsigned agx_ab_gate_variant(unsigned seq, unsigned first, unsigned step, unsigned count) {
  if (!first || !step || seq < first || (seq - first) % step) return 0u;
  const unsigned v = 1u + (seq - first) / step;
  return v < count ? v : 0u;
}

#endif
