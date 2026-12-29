/* SPDX-License-Identifier: MIT
 * Finished shaders across process runs, in the D3D12 runtime's own cache.
 *
 * Contract (d3d12umddi.h, feature D3D12DDI_FEATURE_0021_SHADERCACHING): the
 * runtime gives the driver a get and a store callback for a key and a value of
 * any size. The runtime owns the place, the user's settings, the size limit,
 * app containers and Disk Cleanup. No file of the driver's own.
 *
 * The memory stores (dxbc_translation_cache.h, agx_win32_variant_cache.h) stay
 * the only place programs are used from; one of them that misses asks here,
 * and what the process then makes itself is handed in.
 *
 * - The runtime is only called inside a scope: while a thread creates or
 *   compiles one pipeline, with that pipeline's runtime handle. Outside every
 *   call is a miss and nothing is kept.
 * - A get may run under the driver's locks (the runtime does not enter the
 *   driver for it). A put is queued in the thread and handed over when the
 *   scope ends, where no driver lock is held.
 * - An entry is used only if it is whole and ours: the full key is compared
 *   again, with the sizes, the identity of the build and a BLAKE3 checksum
 *   over everything. Anything else is a miss.
 * - The checksum says that an entry is whole, not who wrote it: whoever may
 *   write the user's cache can forge one. So a caller checks every count and
 *   index of a value before use (agx_win32_disk_reject), and the D3D12 driver
 *   offers no cache in a process with more rights than its user's programs
 *   (DiskProcessRefusal). Native code and NIR are not checked beyond that.
 * - The identity: build of this DLL, pointer size, GPU, every switch of the
 *   environment that is not a trace. Without one the cache is off. */
#ifndef AGX_WIN32_DISK_CACHE_H
#define AGX_WIN32_DISK_CACHE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum agx_win32_disk_kind {
   AGX_WIN32_DISK_TRANSLATION = 1, /* tokens -> NIR and binding map */
   AGX_WIN32_DISK_PASSES = 2,      /* input NIR -> pass record */
   AGX_WIN32_DISK_NATIVE = 3,      /* variant key -> native code */
};
#define AGX_WIN32_DISK_KINDS 3
#define AGX_WIN32_DISK_BIT(kind) (1u << ((kind) - 1))
#define AGX_WIN32_DISK_ALL 7u
/* Only a translation holds NIR, which nir_deserialize reads without checks. A
 * pass record is a fixed struct (the hash of the resulting NIR, and facts), a
 * native entry the code and its facts. With these two alone nothing from the
 * disk reaches nir_deserialize: the passes and the compiler read NIR that this
 * process made. */
#define AGX_WIN32_DISK_WITHOUT_NIR (AGX_WIN32_DISK_BIT(AGX_WIN32_DISK_PASSES) | AGX_WIN32_DISK_BIT(AGX_WIN32_DISK_NATIVE))

#define AGX_WIN32_DISK_VERSION 1u
#define AGX_WIN32_DISK_VALUE_MAX (8u << 20)

/* The runtime's callbacks for one pipeline. 0: success. get with value NULL
 * and *value_size 0 answers the size. The other kinds than these are neither
 * asked for nor stored. */
struct agx_win32_disk_runtime {
   int (*get)(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size,
              void *value, size_t *value_size);
   int (*store)(void *user, enum agx_win32_disk_kind kind, const uint8_t hash[16], const void *key, size_t key_size,
                const void *value, size_t value_size);
   void *user;
   uint32_t kinds; /* AGX_WIN32_DISK_BIT */
};

/* Once per process, before the first scope: the build, the GPU, the switches. */
void agx_win32_disk_identity(const void *data, size_t size);

struct agx_win32_disk_put;
struct agx_win32_disk_scope {
   const struct agx_win32_disk_runtime *runtime;
   struct agx_win32_disk_put *puts;
   struct agx_win32_disk_scope *outer;
};
/* The scope lives on the caller's stack; runtime may be NULL (off). */
void agx_win32_disk_scope_begin(struct agx_win32_disk_scope *scope, const struct agx_win32_disk_runtime *runtime);
void agx_win32_disk_scope_end(struct agx_win32_disk_scope *scope);

/* Whether this thread is in a scope with a runtime that takes this kind:
 * otherwise do not build a key or a value. */
int agx_win32_disk_active(enum agx_win32_disk_kind kind);

/* The value (free() it), or NULL. */
void *agx_win32_disk_get(enum agx_win32_disk_kind kind, const void *key, size_t key_size, size_t *value_size);
void agx_win32_disk_put(enum agx_win32_disk_kind kind, const void *key, size_t key_size, const void *value,
                        size_t value_size);
/* The value of this thread's last hit of this kind breaks a limit of its reader: it counts
 * as bad, not as a hit. */
void agx_win32_disk_reject(enum agx_win32_disk_kind kind);

enum agx_win32_disk_word {
   AGX_WIN32_DISK_GETS,
   AGX_WIN32_DISK_HITS,
   AGX_WIN32_DISK_BAD, /* found, but not a whole entry of ours, or beyond a limit */
   AGX_WIN32_DISK_STORES,
   AGX_WIN32_DISK_REFUSED, /* the runtime did not take a value */
   AGX_WIN32_DISK_READ_BYTES, /* whole entries: with their key and header */
   AGX_WIN32_DISK_WRITTEN_BYTES,
   AGX_WIN32_DISK_WORDS
};
void agx_win32_disk_stats(enum agx_win32_disk_kind kind, uint32_t values[AGX_WIN32_DISK_WORDS]);

#ifdef __cplusplus
}
#endif
#endif
