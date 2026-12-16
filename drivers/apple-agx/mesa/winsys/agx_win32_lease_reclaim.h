/* SPDX-License-Identifier: MIT
 * P1 lease reclaim (PORTAL2-SCENE-QUOTA-DESIGN-2026-12-16, architect 2026-12-16).
 *
 * A render batch ACQUIREs its private scene at submit; the lease returns only
 * when the UMD polls the batch as retired (AgxWin32AsahiBatchPoll ->
 * release_lease). With the D3D12 submission window (16, Q20), a flush that
 * submits many open batches back to back holds every earlier lease, although
 * the GPU has finished them, until the next BatchBegin sweep or until the
 * window is full. At 2560x1600 the KMD's 246-unit per-process quota then
 * refuses the 12th ACQUIRE of Portal 2's frame (Wom1G3PrivateAcquireFailure:
 * branch 11, 11 scenes, 0 release-requested, no job in flight).
 *
 * The contract restored here is Asahi's (buffer.rs: a scene's memory goes back
 * when its job completes): before an ACQUIRE, retire the older submissions the
 * GPU has already completed (non-blocking, oldest first, stop at the first one
 * still running: the GPU completes in order); on a refusal, wait for the
 * oldest older submission (bounded by the retire timeout) and retry. The
 * number of waits is bounded by the older submissions present at the first
 * refusal. When no older submission is left, or a wait does not retire, the
 * function fails exactly as a single ACQUIRE would (the caller keeps its
 * error path).
 *
 * APPLE_AGX_D3D12_LEASE_RECLAIM: default on; exactly "0" = one ACQUIRE as before.
 * Pure: no Windows or Mesa types, so the host test runs it against a quota model.
 */
#ifndef AGX_WIN32_LEASE_RECLAIM_H
#define AGX_WIN32_LEASE_RECLAIM_H

#include <stdint.h>
#include <stdlib.h>

#define AGX_WIN32_LEASE_RECLAIM_WAIT_MS 1000u
#define AGX_WIN32_LEASE_RECLAIM_WORDS 4u /* {pre_released, refusals, waited, retries} */

typedef struct {
  void *ctx;
  /* Older (submitted, not retired) submissions of this backend, oldest first. */
  unsigned (*count)(void *ctx);
  uint64_t (*fence)(void *ctx, unsigned index);
  /* Non-blocking: the GPU has completed this fence. */
  int (*complete)(void *ctx, uint64_t fence);
  /* Retire this submission and release its lease; timeout 0 = only if complete. */
  int (*retire)(void *ctx, uint64_t fence, unsigned timeout_ms);
  /* The ACQUIRE escape; nonzero = granted. */
  int (*acquire)(void *ctx);
} AGX_WIN32_LEASE_RECLAIM_OPS;

/* The winsys binding of one ACQUIRE (agx_win32_gpuva_batch.c lease_* callbacks):
 * opaque so this header stays free of Mesa and Windows types. */
typedef struct {
  void *batch, *backend, *capsule;
  const void *render;
  void *ranges;
} AGX_WIN32_LEASE_RECLAIM_BINDING;

/* Retire completed older submissions, oldest first; stop at the first one the
 * GPU has not completed. Returns how many were retired. */
static inline unsigned
agx_win32_lease_sweep(const AGX_WIN32_LEASE_RECLAIM_OPS *ops)
{
   unsigned released = 0, guard = ops->count(ops->ctx);
   while (guard-- && ops->count(ops->ctx)) {
      const uint64_t f = ops->fence(ops->ctx, 0);
      if (!ops->complete(ops->ctx, f) || !ops->retire(ops->ctx, f, 0))
         break;
      ++released;
   }
   return released;
}

/* One lease for the batch being submitted. stats may be NULL. */
static inline int
agx_win32_lease_acquire(const AGX_WIN32_LEASE_RECLAIM_OPS *ops, int enabled, unsigned stats[AGX_WIN32_LEASE_RECLAIM_WORDS])
{
   unsigned waits;
   if (!enabled)
      return ops->acquire(ops->ctx);
   {
      const unsigned pre = agx_win32_lease_sweep(ops);
      if (stats) stats[0] += pre;
   }
   if (ops->acquire(ops->ctx))
      return 1;
   if (stats) ++stats[1];
   for (waits = ops->count(ops->ctx); waits; --waits) {
      if (!ops->count(ops->ctx))
         break;
      if (!ops->retire(ops->ctx, ops->fence(ops->ctx, 0), AGX_WIN32_LEASE_RECLAIM_WAIT_MS))
         break;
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

/* Receipt words {retired before an ACQUIRE, refusals, waits, retries}: add (may be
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
