/* Process-lifetime, in-memory store for Asahi shader variants.
 *
 * EXP3199: explorer.exe re-creates its shader objects on every virtual
 * desktop switch, and every new agx_uncompiled_shader compiles each variant
 * from NIR again (agx_state.c agx_get_shader_variant): 523 compiles in the
 * run, 27-45 per switch, on the CPU inside the render path. Asahi's own
 * answer is its disk cache (agx_disk_cache.c), which this build cannot use
 * (no ENABLE_SHADER_CACHE, agx_disk_cache_init removed by
 * native-asahi-batch-lifecycle.py, so screen->disk_cache is NULL).
 *
 * The build projection (build-native-asahi-state.py project_variant_cache)
 * routes agx_disk_cache_store/retrieve here. The stored value is exactly the
 * blob Asahi's write_shader produces; the key is the exact key material Asahi
 * hashes (agx_disk_cache_compute_key) plus the stage and the device inputs
 * agx_compile_variant reads (see agx_disk_cache.c in the projected tree).
 *
 * - No filesystem, no shared memory: plain heap memory of this process.
 * - Lookup equality is on the full key bytes (the 64-bit hash only selects
 *   a bucket), so a hash collision cannot return another shader's binary.
 * - Bounded: AGX_WIN32_VARIANT_CACHE_BUDGET bytes of stored keys + blobs,
 *   least-recently-used entries evicted first; an entry larger than the
 *   budget is not stored.
 * - Thread-safe (SRWLOCK on Windows, pthread mutex on the host tests).
 * SPDX-License-Identifier: MIT */
#ifndef AGX_WIN32_VARIANT_CACHE_H
#define AGX_WIN32_VARIANT_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 32 MiB of stored key + blob bytes per process. */
#define AGX_WIN32_VARIANT_CACHE_BUDGET (32u << 20)
/* A receipt (measure-variant-cache) every this many lookups. */
#define AGX_WIN32_VARIANT_CACHE_REPORT_EVERY 64u

/* Receipt words handed to AgxWin32VariantCacheHook, in this order. */
enum agx_win32_variant_cache_word {
   AGX_WIN32_VCACHE_LOOKUPS,
   AGX_WIN32_VCACHE_HITS,
   AGX_WIN32_VCACHE_MISSES,
   AGX_WIN32_VCACHE_STORES,
   AGX_WIN32_VCACHE_EVICTIONS,
   AGX_WIN32_VCACHE_ENTRIES,
   AGX_WIN32_VCACHE_BYTES,
   /* first 8 bytes of the last miss's nir_blake3, little-endian words */
   AGX_WIN32_VCACHE_MISS_TAG_LO,
   AGX_WIN32_VCACHE_MISS_TAG_HI,
   AGX_WIN32_VCACHE_WORDS
};

struct agx_win32_variant_cache_stats {
   uint64_t lookups, hits, misses, stores, evictions, entries, bytes;
   uint8_t last_miss_tag[8];
};

/* Installed by the UMD owner (agx_d3d10_windows.cpp, agx_d3d12_windows.cpp):
 * receives AGX_WIN32_VCACHE_WORDS words every
 * AGX_WIN32_VARIANT_CACHE_REPORT_EVERY lookups, outside the cache lock. */
extern void (*AgxWin32VariantCacheHook)(const uint32_t *values, unsigned count);

/* Returns a malloc'ed copy of the blob stored under exactly these key bytes
 * (the caller frees it), or NULL. tag: 8 bytes recorded as the last miss. */
void *agx_win32_variant_cache_get(const void *key, size_t key_size,
                                  const uint8_t tag[8], size_t *blob_size);

/* Stores a copy; returns 1 when stored (or already present), 0 otherwise. */
int agx_win32_variant_cache_put(const void *key, size_t key_size,
                                const void *blob, size_t blob_size);

void agx_win32_variant_cache_stats(struct agx_win32_variant_cache_stats *out);

/* Host tests only: a different budget, and an empty store. */
void agx_win32_variant_cache_reset_for_test(size_t budget);

#ifdef __cplusplus
}
#endif

#endif
