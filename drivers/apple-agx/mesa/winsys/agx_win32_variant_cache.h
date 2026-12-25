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

/* EXP3205: a hit compiles nothing, so it left no compile receipt (two DXIL
 * shaders with equal NIR share one entry). An entry remembers who filled it;
 * no part of the key, the lookup or the eviction looks at this. */
struct agx_win32_variant_origin {
   uint64_t shader_hash; /* D3D shader whose compile was stored, 0 unknown */
   uint32_t code_hash;   /* agx_win32_variant_code_hash of that compile */
};

/* Words handed to AgxWin32VariantCacheHitHook, one call per hit. */
enum agx_win32_variant_hit_word {
   AGX_WIN32_VHIT_SHADER_HI, /* the shader that asked */
   AGX_WIN32_VHIT_SHADER_LO,
   AGX_WIN32_VHIT_SOURCE_HI, /* the shader whose compile it got */
   AGX_WIN32_VHIT_SOURCE_LO,
   AGX_WIN32_VHIT_STAGE,
   AGX_WIN32_VHIT_NIR_LO, /* first 8 bytes of nir_blake3, little-endian */
   AGX_WIN32_VHIT_NIR_HI,
   AGX_WIN32_VHIT_CODE_SIZE,   /* bytes of the whole binary */
   AGX_WIN32_VHIT_CODE_HASH,   /* of the executable memory of this hit */
   AGX_WIN32_VHIT_SOURCE_CODE_HASH, /* of the compile, taken at the store */
   AGX_WIN32_VHIT_WORDS
};

/* Installed together, and only where compile receipts are (D3D12 owner with
 * AdmissionUmdMeasureEnabled); NULL costs one test per store and per hit.
 * ShaderHook names the D3D shader being compiled on this thread. */
extern uint64_t (*AgxWin32VariantCacheShaderHook)(unsigned stage);
extern void (*AgxWin32VariantCacheHitHook)(const uint32_t *values, unsigned count);

/* FNV-1a 32 */
uint32_t agx_win32_variant_code_hash(const void *code, size_t size);

/* Returns a malloc'ed copy of the blob stored under exactly these key bytes
 * (the caller frees it), or NULL. tag: 8 bytes recorded as the last miss.
 * origin (may be NULL) receives the entry's origin on a hit. */
void *agx_win32_variant_cache_get(const void *key, size_t key_size,
                                  const uint8_t tag[8], size_t *blob_size,
                                  struct agx_win32_variant_origin *origin);

/* Stores a copy; returns 1 when stored (or already present), 0 otherwise.
 * origin may be NULL (unknown). */
int agx_win32_variant_cache_put(const void *key, size_t key_size,
                                const void *blob, size_t blob_size,
                                const struct agx_win32_variant_origin *origin);

void agx_win32_variant_cache_stats(struct agx_win32_variant_cache_stats *out);

/* The key of a stored variant needs the shader's NIR after Asahi's passes
 * (nir_blake3). EXP3286: Portal 2 created 1347 pipelines from 177 shaders and
 * ran those passes for every one, 9.7 s of 12.6 s, to find code that was
 * already here. A record keeps what the passes gave for one input (key: BLAKE3
 * of the input NIR and of all they read besides it, native-asahi-batch-
 * lifecycle.py project_pass_store); the passes then run only when a variant
 * must be compiled.
 * A fixed table: at most AGX_WIN32_PASS_RECORDS records of up to
 * AGX_WIN32_PASS_RECORD_BYTES, the least recently used of a set goes first. */
#define AGX_WIN32_PASS_RECORDS 2048u
#define AGX_WIN32_PASS_RECORD_BYTES 128u

enum agx_win32_pass_store_word {
   AGX_WIN32_PASS_LOOKUPS,
   AGX_WIN32_PASS_HITS,
   AGX_WIN32_PASS_ENTRIES,
   AGX_WIN32_PASS_EVICTIONS,
   AGX_WIN32_PASS_LATE,   /* passes run after a hit: a variant was compiled,
                           * or APPLE_AGX_D3D12_PASS_CACHE_CHECK=1 */
   AGX_WIN32_PASS_DIFFER, /* of those, with another result than the record */
   AGX_WIN32_PASS_LAST,   /* 1: the row of agx_win32_pass_store_last */
   AGX_WIN32_PASS_WORDS
};
/* Receives the words every AGX_WIN32_VARIANT_CACHE_REPORT_EVERY lookups, at
 * once at each of the first 64 differences, and from
 * agx_win32_pass_store_last. */
extern void (*AgxWin32PassStoreHook)(const uint32_t *values, unsigned count);

/* 1 and the record of exactly this key and size, or 0. */
int agx_win32_pass_store_get(const uint8_t key[32], void *record, size_t size);
void agx_win32_pass_store_put(const uint8_t key[32], const void *record, size_t size);
void agx_win32_pass_store_late(int differ);
/* The words after the last full AGX_WIN32_VARIANT_CACHE_REPORT_EVERY, for the
 * end of a device or process. Never waits: a thread that ExitProcess ended may
 * own the lock; then there is no row. */
void agx_win32_pass_store_last(void);
void agx_win32_pass_store_stats(uint32_t values[AGX_WIN32_PASS_WORDS]);

/* Host tests only: a different budget, and an empty store. */
void agx_win32_variant_cache_reset_for_test(size_t budget);

#ifdef __cplusplus
}
#endif

#endif
