/* SPDX-License-Identifier: MIT
 * P1 lease reclaim (PORTAL2-SCENE-QUOTA-DESIGN-2026-12-16, architect 2026-12-16).
 * A render batch ACQUIREs its private scene at submit; the lease returned only
 * when the UMD polled the batch as retired (AgxWin32AsahiBatchPoll ->
 * release_lease). With the D3D12 submission window (16, Q20), a flush that
 * submits many open batches back to back holds every earlier lease, although
 * the GPU has finished them, until the next BatchBegin sweep or until the
 * window is full. At 2560x1600 the KMD's 246-unit per-process quota then
 * refuses the 12th ACQUIRE of Portal 2's frame (Wom1G3PrivateAcquireFailure:
 * branch 11, 11 scenes, 0 release-requested, no job in flight).
 * The contract restored here is Asahi's (buffer.rs: a scene's memory goes back
 * when its job completes): before an ACQUIRE, release the scene leases of the
 * older submissions the GPU has already completed (non-blocking, oldest first,
 * stop at the first one still running: the GPU completes in order); on a
 * refusal, wait for the oldest older submission that still holds a lease
 * (bounded by the release timeout), release it and retry. The number of waits
 * is bounded by the older submissions present at the first refusal. When no
 * lease is left to release, or a wait does not complete, the function fails
 * exactly as a single ACQUIRE would (the caller keeps its error path).
 * 3079 (architect 2026-12-16, EXP3175 / EXP3186 launch rule): only the LEASE
 * returns early. The submission is not retired here: its residency set stays
 * in the space and is evicted at the old points (the BatchBegin sweep,
 * retire_held, BatchPoll), so this path adds no Evict and no paging work.
 * APPLE_AGX_D3D12_LEASE_RECLAIM: default on; exactly "0" = one ACQUIRE as before.
 * Pure: no Windows or Mesa types, so the host test runs it against a quota model.
 */
#ifndef AGX_WIN32_LEASE_RECLAIM_H
#define AGX_WIN32_LEASE_RECLAIM_H

#include <stdint.h>
#include <stdlib.h>

#define AGX_WIN32_LEASE_RECLAIM_WAIT_MS 1000u
#define AGX_WIN32_LEASE_RECLAIM_WORDS 4u /* {pre_released, refusals, waited, retries} */

/* release() results */
#define AGX_WIN32_LEASE_FAILED 0   /* not complete (timeout 0), the wait failed, or the escape failed */
#define AGX_WIN32_LEASE_NONE 1     /* nothing to release: no lease held, or not this context's batch */
#define AGX_WIN32_LEASE_RELEASED 2 /* the lease was returned now */

typedef struct {
  void *ctx;
  /* Older (submitted, not retired) submissions of this backend, oldest first. */
  unsigned (*count)(void *ctx);
  uint64_t (*fence)(void *ctx, unsigned index);
  /* Non-blocking: the GPU has completed this fence. */
  int (*complete)(void *ctx, uint64_t fence);
  /* Return the scene lease of older submission `index` (never retires or evicts
   * it); timeout 0 = only if its fence is complete, else wait up to timeout_ms. */
  int (*release)(void *ctx, unsigned index, unsigned timeout_ms);
  /* The ACQUIRE escape; nonzero = granted. */
  int (*acquire)(void *ctx);
} AGX_WIN32_LEASE_RECLAIM_OPS;

/* The winsys binding of one ACQUIRE (agx_win32_gpuva_batch.c lease_* callbacks):
 * opaque so this header stays free of Mesa and Windows types. */
typedef struct {
  void *batch, *backend, *capsule;
  const void *render;
  void *ranges;
  /* Receipt: the last fence waited for, how many waits, and the scenes (and
   * their units) the older submissions held when that wait began. */
  uint64_t waited;
  unsigned waits, held, units;
} AGX_WIN32_LEASE_RECLAIM_BINDING;

/* Receipt only: the 64 KiB units of a scene by its id, from its ACQUIRE. A
 * scene keeps its storage and id for life, so one word per entry (id << 16 |
 * units, written whole) needs no lock; a displaced entry reads as 0. units 0
 * looks up. */
#define AGX_WIN32_SCENE_USE_WORDS 8u
static inline unsigned
agx_win32_scene_units(uint64_t scene, unsigned units)
{
   static volatile uint64_t known[256];
   const uint64_t key = scene << 16;
   if (units)
      known[scene % 256u] = key | (units & 0xffffu);
   const uint64_t entry = known[scene % 256u];
   return (entry & ~(uint64_t)0xffffu) == key ? (unsigned)(entry & 0xffffu) : 0u;
}

/* Receipt only: whether `scenes` or `units` in use is more than ever before. */
static inline int
agx_win32_scene_peak(unsigned scenes, unsigned units)
{
   static volatile unsigned most_scenes, most_units;
   const int peak = scenes > most_scenes || units > most_units;
   if (scenes > most_scenes) most_scenes = scenes;
   if (units > most_units) most_units = units;
   return peak;
}

/* Release the leases of completed older submissions, oldest first; stop at the
 * first one the GPU has not completed. Entries whose lease is already back are
 * passed over. Returns how many leases were released. */
static inline unsigned
agx_win32_lease_sweep(const AGX_WIN32_LEASE_RECLAIM_OPS *ops)
{
   unsigned released = 0, i, n = ops->count(ops->ctx);
   for (i = 0; i < n; ++i) {
      int r;
      if (!ops->complete(ops->ctx, ops->fence(ops->ctx, i)))
         break;
      r = ops->release(ops->ctx, i, 0);
      if (r == AGX_WIN32_LEASE_FAILED)
         break;
      if (r == AGX_WIN32_LEASE_RELEASED)
         ++released;
   }
   return released;
}

/* One lease for the batch being submitted. stats may be NULL. */
static inline int
agx_win32_lease_acquire(const AGX_WIN32_LEASE_RECLAIM_OPS *ops, int enabled, unsigned stats[AGX_WIN32_LEASE_RECLAIM_WORDS])
{
   unsigned i, n;
   if (!enabled)
      return ops->acquire(ops->ctx);
   {
      const unsigned pre = agx_win32_lease_sweep(ops);
      if (stats) stats[0] += pre;
   }
   if (ops->acquire(ops->ctx))
      return 1;
   if (stats) ++stats[1];
   /* At most one wait per older submission present at the refusal. */
   n = ops->count(ops->ctx);
   for (i = 0; i < n && i < ops->count(ops->ctx); ++i) {
      const int r = ops->release(ops->ctx, i, AGX_WIN32_LEASE_RECLAIM_WAIT_MS);
      if (r == AGX_WIN32_LEASE_FAILED)
         break;
      if (r == AGX_WIN32_LEASE_NONE)
         continue;
      if (stats) ++stats[2];
      {
         const unsigned more = agx_win32_lease_sweep(ops);
         if (stats) stats[0] += more;
      }
      if (stats) ++stats[3];
      if (ops->acquire(ops->ctx))
         return 1;
   }
   return 0;
}

/* Receipt words {leases released before an ACQUIRE, refusals, waits, retries}: add (may be
 * NULL) and, when out is not NULL, read and reset (agx_win32_gpuva_batch.c). Returns the
 * switch state, so an MSVC /sdl caller need not include this header's getenv. */
#ifdef __cplusplus
extern "C" {
#endif
int AgxWin32AsahiLeaseReclaimWords(const unsigned add[4], unsigned out[4]);
#ifdef __cplusplus
}
#endif

/* Read once; exactly "0" turns the reclaim off. A benign race: every thread computes the same value. */
static inline int
agx_win32_lease_reclaim_enabled(void)
{
   static int mode; /* 0 unread, 1 on, 2 off */
   if (!mode) {
      const char *v = getenv("APPLE_AGX_D3D12_LEASE_RECLAIM");
      mode = v && v[0] == '0' && !v[1] ? 2 : 1;
   }
   return mode == 1;
}

#endif
