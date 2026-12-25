/* See agx_win32_sync.h. The semantics are those of drm_syncobj.c: a timeline
 * point is reached when every earlier point is, a wait for a point nobody
 * submitted yet needs WAIT_FOR_SUBMIT, a timeout is an absolute time. */
#include "agx_win32_sync.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "agx_win32_backend.h"
#include "agx_win32_kernel.h"
#include "c11/threads.h"
#include "drm-uapi/drm.h"
#include "util/os_time.h"
#include "util/u_sync_provider.h"

#define MAX_SYNCS (1u << 20)
/* How often a wait for the GPU looks whether the device still runs. */
#define CHECK_MS 1000

struct point {
   uint64_t point, gpu; /* reached when the GPU fence has the value gpu */
};

struct sync {
   bool used;
   uint32_t count, capacity;
   uint64_t value;        /* the highest point reached; a binary object: 0, 1 */
   struct point *pending; /* point and gpu both grow */
};

struct waiter {
   HANDLE event;
   struct waiter *next;
};

struct agx_win32_syncs {
   const struct agx_win32_backend *backend;
   struct agx_win32_device *device;
   mtx_t lock;
   struct sync *items;
   uint32_t capacity;
   struct waiter *waiters;
   volatile LONG stopped;
};

struct agx_win32_syncs *
agx_win32_syncs_create(const struct agx_win32_backend *backend,
                       struct agx_win32_device *device)
{
   struct agx_win32_syncs *syncs = calloc(1, sizeof(*syncs));
   if (!syncs)
      return NULL;
   syncs->backend = backend;
   syncs->device = device;
   mtx_init(&syncs->lock, mtx_plain);
   return syncs;
}

void
agx_win32_syncs_destroy(struct agx_win32_syncs *syncs)
{
   for (uint32_t i = 0; i < syncs->capacity; ++i)
      free(syncs->items[i].pending);
   free(syncs->items);
   mtx_destroy(&syncs->lock);
   free(syncs);
}

/* Caller holds the lock. */
static void
wake(struct agx_win32_syncs *syncs)
{
   for (struct waiter *w = syncs->waiters; w; w = w->next)
      SetEvent(w->event);
}

void
agx_win32_syncs_stop(struct agx_win32_syncs *syncs)
{
   InterlockedExchange(&syncs->stopped, 1);
   mtx_lock(&syncs->lock);
   wake(syncs);
   mtx_unlock(&syncs->lock);
}

bool
agx_win32_syncs_stopped(struct agx_win32_syncs *syncs)
{
   return InterlockedCompareExchange(&syncs->stopped, 0, 0) != 0;
}

static struct sync *
sync_get(struct agx_win32_syncs *syncs, uint32_t handle)
{
   return handle && handle < syncs->capacity && syncs->items[handle].used
             ? &syncs->items[handle] : NULL;
}

/* Moves the points the GPU has reached from the list to the value. */
static void
settle(struct sync *sync, uint64_t done)
{
   uint32_t reached = 0;

   while (reached < sync->count && sync->pending[reached].gpu <= done)
      sync->value = sync->pending[reached++].point;
   if (reached) {
      sync->count -= reached;
      memmove(sync->pending, sync->pending + reached,
              sync->count * sizeof(*sync->pending));
   }
}

enum state { UNSUBMITTED, PENDING, REACHED };

static enum state
look(struct sync *sync, uint64_t point, uint64_t done, uint64_t *gpu)
{
   settle(sync, done);
   if (point ? sync->value >= point : sync->value && !sync->count)
      return REACHED;
   for (uint32_t i = 0; i < sync->count; ++i) {
      if (point ? sync->pending[i].point >= point : i + 1 == sync->count) {
         *gpu = sync->pending[i].gpu;
         return PENDING;
      }
   }
   return UNSUBMITTED;
}

static uint64_t
last_point(const struct sync *sync)
{
   return sync->count ? sync->pending[sync->count - 1].point : sync->value;
}

static int
set(struct sync *sync, uint64_t point, uint64_t gpu, uint64_t done)
{
   settle(sync, done);
   if (sync->count == sync->capacity) {
      uint32_t capacity = sync->capacity ? sync->capacity * 2 : 4;
      struct point *pending = realloc(sync->pending, capacity * sizeof(*pending));
      if (!pending)
         return ENOMEM;
      sync->pending = pending;
      sync->capacity = capacity;
   }

   if (!point) { /* binary: a new fence replaces the old one */
      sync->count = 0;
      sync->value = 0;
      point = 1;
   } else {
      const uint64_t last = last_point(sync);
      if (sync->count && gpu < sync->pending[sync->count - 1].gpu)
         gpu = sync->pending[sync->count - 1].gpu;
      if (point <= last) {
         /* DRM takes this too (drm_syncobj_add_point, dma_fence_chain_init), and
          * Honeykrisp's first submission does it: a new chain begins at the last
          * point, and no point up to there is reached before the new fence. */
         point = last;
         sync->count = 0;
         sync->value = 0;
      }
   }
   if (!sync->count && gpu <= done)
      sync->value = point;
   else
      sync->pending[sync->count++] = (struct point){point, gpu};
   return 0;
}

/* Takes the lock and reads the GPU fence. */
static int
enter(struct agx_win32_syncs *syncs, uint64_t *done)
{
   int error = agx_win32_syncs_stopped(syncs)
                  ? EIO : syncs->backend->fence_done(syncs->device, done);
   if (error)
      agx_win32_syncs_stop(syncs);
   else
      mtx_lock(&syncs->lock);
   return error;
}

int
agx_win32_syncs_submitted(struct agx_win32_syncs *syncs, uint32_t handle,
                          uint64_t point)
{
   uint64_t done, gpu;
   int error = enter(syncs, &done);
   if (error)
      return error;
   struct sync *sync = sync_get(syncs, handle);
   if (!sync || look(sync, point, done, &gpu) == UNSUBMITTED)
      error = EINVAL;
   mtx_unlock(&syncs->lock);
   return error;
}

int
agx_win32_syncs_attachable(struct agx_win32_syncs *syncs, uint32_t handle)
{
   mtx_lock(&syncs->lock);
   const bool valid = sync_get(syncs, handle) != NULL;
   mtx_unlock(&syncs->lock);
   return valid ? 0 : EINVAL;
}

int
agx_win32_syncs_attach(struct agx_win32_syncs *syncs, uint32_t handle,
                       uint64_t point, uint64_t value)
{
   uint64_t done;
   int error = enter(syncs, &done);
   if (error)
      return error;
   struct sync *sync = sync_get(syncs, handle);
   error = sync ? set(sync, point, value, done) : EINVAL;
   wake(syncs);
   mtx_unlock(&syncs->lock);
   return error;
}

/* The calls of libdrm: 0, or -1 and errno. */

static int
finish(int error)
{
   if (!error)
      return 0;
   errno = error;
   return -1;
}

int
agx_win32_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   uint32_t i = 1;
   int error = 0;

   if (!syncs)
      return finish(EBADF);
   if (agx_win32_syncs_stopped(syncs))
      return finish(EIO);
   mtx_lock(&syncs->lock);
   while (i < syncs->capacity && syncs->items[i].used)
      ++i;
   if (i >= syncs->capacity) {
      uint32_t capacity = syncs->capacity ? syncs->capacity * 2 : 64;
      struct sync *items = capacity > MAX_SYNCS
                              ? NULL : realloc(syncs->items, capacity * sizeof(*items));
      if (items) {
         memset(items + syncs->capacity, 0,
                (capacity - syncs->capacity) * sizeof(*items));
         syncs->items = items;
         syncs->capacity = capacity;
      } else {
         error = ENOMEM;
      }
   }
   if (!error) {
      syncs->items[i] = (struct sync){
         .used = true, .value = (flags & DRM_SYNCOBJ_CREATE_SIGNALED) ? 1 : 0};
      *handle = i;
   }
   mtx_unlock(&syncs->lock);
   return finish(error);
}

int
agx_win32_syncobj_destroy(int fd, uint32_t handle)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   if (!syncs)
      return finish(EBADF);
   mtx_lock(&syncs->lock);
   struct sync *sync = sync_get(syncs, handle);
   if (sync) {
      free(sync->pending);
      *sync = (struct sync){0};
      wake(syncs); /* a wait for it ends with EINVAL */
   }
   mtx_unlock(&syncs->lock);
   return finish(sync ? 0 : EINVAL);
}

/* points == NULL: binary objects. */
int
agx_win32_syncobj_timeline_signal(int fd, const uint32_t *handles,
                                  uint64_t *points, uint32_t count)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   uint64_t done;
   if (!syncs)
      return finish(EBADF);
   int error = enter(syncs, &done);
   if (error)
      return finish(error);
   for (uint32_t i = 0; i < count && !error; ++i) {
      struct sync *sync = sync_get(syncs, handles[i]);
      error = sync ? set(sync, points ? points[i] : 0, 0, done) : EINVAL;
   }
   wake(syncs);
   mtx_unlock(&syncs->lock);
   return finish(error);
}

static int
syncobj_reset(int fd, const uint32_t *handles, uint32_t count)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   int error = 0;
   if (!syncs)
      return finish(EBADF);
   mtx_lock(&syncs->lock);
   for (uint32_t i = 0; i < count; ++i) {
      struct sync *sync = sync_get(syncs, handles[i]);
      if (sync)
         sync->count = 0, sync->value = 0;
      else
         error = EINVAL;
   }
   mtx_unlock(&syncs->lock);
   return finish(error);
}

static int
syncobj_query(int fd, const uint32_t *handles, uint64_t *points, uint32_t count,
              uint32_t flags)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   uint64_t done;
   if (!syncs)
      return finish(EBADF);
   int error = enter(syncs, &done);
   if (error)
      return finish(error);
   for (uint32_t i = 0; i < count; ++i) {
      struct sync *sync = sync_get(syncs, handles[i]);
      if (!sync) {
         error = EINVAL;
         continue;
      }
      settle(sync, done);
      points[i] = (flags & DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED)
                     ? last_point(sync) : sync->value;
   }
   mtx_unlock(&syncs->lock);
   return finish(error);
}

/* The destination point is reached with the source point, which may still wait
 * for the GPU but must have been submitted. */
int
agx_win32_syncobj_transfer(int fd, uint32_t dst, uint64_t dst_point,
                           uint32_t src, uint64_t src_point, uint32_t flags)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   uint64_t done, gpu = 0;
   if (!syncs)
      return finish(EBADF);
   if (flags)
      return finish(EINVAL);
   int error = enter(syncs, &done);
   if (error)
      return finish(error);
   struct sync *from = sync_get(syncs, src), *to = sync_get(syncs, dst);
   if (!from || !to || look(from, src_point, done, &gpu) == UNSUBMITTED)
      error = EINVAL;
   else
      error = set(to, dst_point, gpu, done);
   wake(syncs);
   mtx_unlock(&syncs->lock);
   return finish(error);
}

/* One look at every object. ETIME: not yet, and *target is the value of the
 * GPU fence that could change the answer, or 0 when only a CPU call can. */
static int
wait_look(struct agx_win32_syncs *syncs, const uint32_t *handles,
          const uint64_t *points, unsigned count, unsigned flags,
          uint64_t done, uint64_t *target, uint32_t *first)
{
   const bool all = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL;
   const bool available = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE;
   const bool later = available || (flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT);
   unsigned ready = 0;

   *target = 0;
   for (unsigned i = 0; i < count; ++i) {
      struct sync *sync = sync_get(syncs, handles[i]);
      uint64_t gpu = 0;
      enum state state = sync ? look(sync, points ? points[i] : 0, done, &gpu)
                              : UNSUBMITTED;
      if (!sync || (state == UNSUBMITTED && !later))
         return EINVAL;
      if (state == REACHED || (state == PENDING && available)) {
         if (!ready++ && first)
            *first = i;
      } else if (state == PENDING &&
                 (!*target || (all ? gpu > *target : gpu < *target))) {
         *target = gpu;
      }
   }
   return ready == count || (!all && ready) ? 0 : ETIME;
}

/* timeout_nsec is an absolute monotonic time, as in DRM. */
int
agx_win32_syncobj_timeline_wait(int fd, uint32_t *handles, uint64_t *points,
                                unsigned count, int64_t timeout_nsec,
                                unsigned flags, uint32_t *first_signaled)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   struct waiter self = {0};
   uint64_t done, target, asked = 0;
   int error;

   if (!syncs)
      return finish(EBADF);
   for (;;) {
      error = enter(syncs, &done);
      if (error)
         break;
      error = wait_look(syncs, handles, points, count, flags, done, &target,
                        first_signaled);
      const int64_t now = os_time_get_nano();
      if (error != ETIME || timeout_nsec <= now) {
         mtx_unlock(&syncs->lock);
         break;
      }
      if (!self.event) {
         self.event = CreateEventW(NULL, FALSE, FALSE, NULL);
         if (!self.event) {
            mtx_unlock(&syncs->lock);
            error = ENOMEM;
            break;
         }
         self.next = syncs->waiters;
         syncs->waiters = &self;
      }
      mtx_unlock(&syncs->lock);

      /* The kernel sets the event at once if the fence is there already. An
       * earlier request that is still open only wakes this wait too soon. */
      if (target && target != asked) {
         error = syncs->backend->fence_wait(syncs->device, target, self.event);
         if (error) {
            agx_win32_syncs_stop(syncs);
            break;
         }
         asked = target;
      }
      const int64_t left = (timeout_nsec - now - 1) / 1000000 + 1;
      const DWORD ms = left < CHECK_MS ? (DWORD)left : CHECK_MS;
      if (WaitForSingleObject(self.event, ms) == WAIT_TIMEOUT &&
          ms == CHECK_MS && target) {
         error = syncs->backend->check(syncs->device);
         if (error) {
            agx_win32_syncs_stop(syncs);
            break;
         }
      }
   }

   if (self.event) {
      mtx_lock(&syncs->lock);
      struct waiter **link = &syncs->waiters;
      while (*link != &self)
         link = &(*link)->next;
      *link = self.next;
      mtx_unlock(&syncs->lock);
      CloseHandle(self.event); /* the kernel holds its own reference */
   }
   return finish(error);
}

int
agx_win32_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_fd)
{
   (void)fd;
   (void)handle;
   (void)sync_fd;
   return finish(ENOSYS);
}

/* The same calls for the Vulkan runtime. */

struct provider {
   struct util_sync_provider base;
   int fd;
};
#define FD(p) (((struct provider *)(p))->fd)

static int
provider_create(struct util_sync_provider *p, uint32_t flags, uint32_t *handle)
{
   return agx_win32_syncobj_create(FD(p), flags, handle);
}

static int
provider_destroy(struct util_sync_provider *p, uint32_t handle)
{
   return agx_win32_syncobj_destroy(FD(p), handle);
}

static int
provider_handle_to_fd(struct util_sync_provider *p, uint32_t handle, int *fd)
{
   return agx_win32_syncobj_export_sync_file(FD(p), handle, fd);
}

static int
provider_fd_to_handle(struct util_sync_provider *p, int fd, uint32_t *handle)
{
   (void)p;
   (void)fd;
   (void)handle;
   return finish(ENOSYS);
}

static int
provider_import_sync_file(struct util_sync_provider *p, uint32_t handle, int fd)
{
   (void)p;
   (void)handle;
   (void)fd;
   return finish(ENOSYS);
}

static int
provider_wait(struct util_sync_provider *p, uint32_t *handles, unsigned count,
              int64_t timeout, unsigned flags, uint32_t *first)
{
   return agx_win32_syncobj_timeline_wait(FD(p), handles, NULL, count, timeout,
                                          flags, first);
}

static int
provider_reset(struct util_sync_provider *p, const uint32_t *handles,
               uint32_t count)
{
   return syncobj_reset(FD(p), handles, count);
}

static int
provider_signal(struct util_sync_provider *p, const uint32_t *handles,
                uint32_t count)
{
   return agx_win32_syncobj_timeline_signal(FD(p), handles, NULL, count);
}

static int
provider_timeline_signal(struct util_sync_provider *p, const uint32_t *handles,
                         uint64_t *points, uint32_t count)
{
   return agx_win32_syncobj_timeline_signal(FD(p), handles, points, count);
}

static int
provider_timeline_wait(struct util_sync_provider *p, uint32_t *handles,
                       uint64_t *points, unsigned count, int64_t timeout,
                       unsigned flags, uint32_t *first)
{
   return agx_win32_syncobj_timeline_wait(FD(p), handles, points, count, timeout,
                                          flags, first);
}

static int
provider_query(struct util_sync_provider *p, uint32_t *handles,
               uint64_t *points, uint32_t count, uint32_t flags)
{
   return syncobj_query(FD(p), handles, points, count, flags);
}

static int
provider_transfer(struct util_sync_provider *p, uint32_t dst,
                  uint64_t dst_point, uint32_t src, uint64_t src_point,
                  uint32_t flags)
{
   return agx_win32_syncobj_transfer(FD(p), dst, dst_point, src, src_point, flags);
}

static void
provider_finalize(struct util_sync_provider *p)
{
   free(p);
}

static struct util_sync_provider *
provider_clone(struct util_sync_provider *p)
{
   return agx_win32_sync_provider(FD(p));
}

struct util_sync_provider *
agx_win32_sync_provider(int fd)
{
   struct provider *p = calloc(1, sizeof(*p));
   if (!p)
      return NULL;

   p->fd = fd;
   p->base = (struct util_sync_provider){
      .create = provider_create,
      .destroy = provider_destroy,
      .handle_to_fd = provider_handle_to_fd,
      .fd_to_handle = provider_fd_to_handle,
      .import_sync_file = provider_import_sync_file,
      .export_sync_file = provider_handle_to_fd,
      .wait = provider_wait,
      .reset = provider_reset,
      .signal = provider_signal,
      .timeline_signal = provider_timeline_signal,
      .timeline_wait = provider_timeline_wait,
      .query = provider_query,
      .transfer = provider_transfer,
      .finalize = provider_finalize,
      .clone = provider_clone,
   };
   return &p->base;
}
