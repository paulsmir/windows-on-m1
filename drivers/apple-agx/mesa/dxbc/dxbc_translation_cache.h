/* Process-lifetime store of translated shaders (DXIL or DXBC tokens -> NIR).
 *
 * EXP3286: an application that creates its pipelines while it draws asked for
 * 550 translations of 99 different shaders in one run, and each repeat cost
 * the whole translation again. The variant store (agx_win32_variant_cache.h)
 * comes later: its key is the translated NIR.
 *
 * - In memory. Behind it, for the next run of the program and only inside a
 *   pipeline's scope, the runtime's cache (../winsys/agx_win32_disk_cache.h).
 * - A lookup compares every key byte (the hash only pre-selects), and the key
 *   holds everything the translators read: the program, stage, slot limits
 *   (with the frontend flags in them), pass-through registers, stream output,
 *   compiler options and the translators' environment switches.
 * - The stored NIR carries a checksum; an entry that does not check out is
 *   dropped and the caller translates.
 * - Bounded: DXBC_TRANSLATION_CACHE_BUDGET bytes of keys + NIR, least recently
 *   used first out. Thread-safe.
 * SPDX-License-Identifier: MIT */
#ifndef DXBC_TRANSLATION_CACHE_H
#define DXBC_TRANSLATION_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "dxbc_bindings.h"

#ifdef __cplusplus
extern "C" {
#endif

struct nir_shader;
struct nir_shader_compiler_options;
struct dxbc_nir_xfb;

#define DXBC_TRANSLATION_CACHE_BUDGET (16u << 20)
#define DXBC_TRANSLATION_CACHE_ENTRIES 1024u

struct dxbc_translation_input {
   const uint32_t *tokens;
   size_t bytes;
   uint32_t stage;
   const uint32_t *limits; /* DXBC_BINDING_KIND_COUNT words */
   uint32_t passthrough_registers, passthrough_positions;
   const struct dxbc_nir_xfb *xfb; /* or NULL */
   const struct nir_shader_compiler_options *options;
};

struct dxbc_translation_stats {
   uint32_t hits, misses, entries, bytes, evictions, dropped;
};

/* The translation of exactly this input (owned by the caller, ralloc), or
 * NULL; map is written on success only. */
struct nir_shader *dxbc_translation_cache_get(const struct dxbc_translation_input *in,
                                              struct dxbc_binding_map *map);
/* Keeps a copy; failure to keep one is silent. */
void dxbc_translation_cache_put(const struct dxbc_translation_input *in, const struct nir_shader *nir,
                                const struct dxbc_binding_map *map);
void dxbc_translation_cache_stats(struct dxbc_translation_stats *out);

/* Host tests: an empty store with this budget; damage to the newest entry
 * (0 flips a NIR byte, 1 cuts the NIR short). */
void dxbc_translation_cache_reset_for_test(size_t budget);
void dxbc_translation_cache_damage_for_test(int how);

#ifdef __cplusplus
}
#endif

#endif
