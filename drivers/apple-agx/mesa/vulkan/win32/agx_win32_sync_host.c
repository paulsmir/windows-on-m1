/* Sync objects as host fences, for the DRM syncobj calls of the driver.
 *
 * No command reaches a GPU yet, so every fence is signalled by the CPU and one
 * table for the process is enough. Fences the GPU signals (WDDM monitored
 * fences) replace this file together with the first submission. */
#include "agx_win32_kernel.h"

#include <errno.h>
#include <stdlib.h>

#include "c11/threads.h"
#include "drm-uapi/drm.h"
#include "util/os_time.h"
#include "util/u_sync_provider.h"

#define MAX_SYNCS 65536u

/* One monotonic value serves both kinds: a binary object is signalled when the
 * value is not zero, a timeline point when the value has reached it. */
struct host_sync {
   bool used;
   uint64_t value;
};

static struct {
   mtx_t lock;
   cnd_t changed;
   struct host_sync syncs[MAX_SYNCS];
} host;

static once_flag once = ONCE_FLAG_INIT;

static void
init(void)
{
   mtx_init(&host.lock, mtx_plain);
   cnd_init(&host.changed);
}

static int
fail(int error)
{
   errno = error;
   return -1;
}

/* Caller holds the lock. */
static struct host_sync *
host_sync_get(uint32_t handle)
{
   return handle && handle < MAX_SYNCS && host.syncs[handle].used
             ? &host.syncs[handle] : NULL;
}

int
agx_win32_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
   uint32_t i;

   (void)fd;
   call_once(&once, init);
   mtx_lock(&host.lock);
   for (i = 1; i < MAX_SYNCS && host.syncs[i].used; ++i)
      ;
   if (i < MAX_SYNCS)
      host.syncs[i] =
         (struct host_sync){true, (flags & DRM_SYNCOBJ_CREATE_SIGNALED) ? 1 : 0};
   mtx_unlock(&host.lock);
   if (i == MAX_SYNCS)
      return fail(ENOMEM);
   *handle = i;
   return 0;
}

int
agx_win32_syncobj_destroy(int fd, uint32_t handle)
{
   (void)fd;
   mtx_lock(&host.lock);
   struct host_sync *sync = host_sync_get(handle);
   if (sync)
      *sync = (struct host_sync){0};
   mtx_unlock(&host.lock);
   return sync ? 0 : fail(EINVAL);
}

/* points == NULL: signal the binary objects; reset sets them back to 0. */
static int
host_sync_set(const uint32_t *handles, const uint64_t *points, uint32_t count,
              bool reset)
{
   int result = 0;

   mtx_lock(&host.lock);
   for (uint32_t i = 0; i < count; ++i) {
      struct host_sync *sync = host_sync_get(handles[i]);
      uint64_t value = points && points[i] ? points[i] : 1;
      if (!sync)
         result = -1;
      else if (reset)
         sync->value = 0;
      else if (sync->value < value)
         sync->value = value;
   }
   cnd_broadcast(&host.changed);
   mtx_unlock(&host.lock);
   return result ? fail(EINVAL) : 0;
}

int
agx_win32_syncobj_timeline_signal(int fd, const uint32_t *handles,
                                  uint64_t *points, uint32_t count)
{
   (void)fd;
   return host_sync_set(handles, points, count, false);
}

/* timeout_nsec is an absolute monotonic time, as in DRM. */
int
agx_win32_syncobj_timeline_wait(int fd, uint32_t *handles, uint64_t *points,
                                unsigned count, int64_t timeout_nsec,
                                unsigned flags, uint32_t *first_signaled)
{
   const bool all = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL;
   (void)fd;

   mtx_lock(&host.lock);
   for (;;) {
      unsigned ready = 0;
      for (unsigned i = 0; i < count; ++i) {
         struct host_sync *sync = host_sync_get(handles[i]);
         uint64_t point = points && points[i] ? points[i] : 1;
         if (!sync) {
            mtx_unlock(&host.lock);
            return fail(EINVAL);
         }
         if (sync->value >= point) {
            if (!ready && first_signaled)
               *first_signaled = i;
            ++ready;
         }
      }
      if (ready == count || (!all && ready)) {
         mtx_unlock(&host.lock);
         return 0;
      }

      int64_t left = timeout_nsec - os_time_get_nano();
      if (left <= 0) {
         mtx_unlock(&host.lock);
         return fail(ETIME);
      }
      /* Wake at least every 100 ms: cnd_timedwait uses the wall clock. */
      if (left > 100000000)
         left = 100000000;
      struct timespec until;
      timespec_get(&until, TIME_UTC);
      left += until.tv_nsec;
      until.tv_sec += left / 1000000000;
      until.tv_nsec = left % 1000000000;
      cnd_timedwait(&host.changed, &host.lock, &until);
   }
}

/* The source point must already be signalled: nothing here is ever pending on
 * a GPU, and a silent success would hide a missing fence. */
int
agx_win32_syncobj_transfer(int fd, uint32_t dst, uint64_t dst_point,
                           uint32_t src, uint64_t src_point, uint32_t flags)
{
   (void)fd;
   (void)flags;
   mtx_lock(&host.lock);
   struct host_sync *from = host_sync_get(src);
   bool ready = from && from->value >= (src_point ? src_point : 1);
   mtx_unlock(&host.lock);
   return ready ? host_sync_set(&dst, &dst_point, 1, false) : fail(EINVAL);
}

int
agx_win32_syncobj_export_sync_file(int fd, uint32_t handle, int *sync_fd)
{
   (void)fd;
   (void)handle;
   (void)sync_fd;
   return fail(ENOSYS);
}

static int
provider_create(struct util_sync_provider *p, uint32_t flags, uint32_t *handle)
{
   (void)p;
   return agx_win32_syncobj_create(0, flags, handle);
}

static int
provider_destroy(struct util_sync_provider *p, uint32_t handle)
{
   (void)p;
   return agx_win32_syncobj_destroy(0, handle);
}

static int
provider_handle_to_fd(struct util_sync_provider *p, uint32_t handle, int *fd)
{
   (void)p;
   return agx_win32_syncobj_export_sync_file(0, handle, fd);
}

static int
provider_fd_to_handle(struct util_sync_provider *p, int fd, uint32_t *handle)
{
   (void)p;
   (void)fd;
   (void)handle;
   return fail(ENOSYS);
}

static int
provider_import_sync_file(struct util_sync_provider *p, uint32_t handle, int fd)
{
   (void)p;
   (void)handle;
   (void)fd;
   return fail(ENOSYS);
}

static int
provider_wait(struct util_sync_provider *p, uint32_t *handles, unsigned count,
              int64_t timeout, unsigned flags, uint32_t *first)
{
   (void)p;
   return agx_win32_syncobj_timeline_wait(0, handles, NULL, count,
                                          timeout, flags, first);
}

static int
provider_reset(struct util_sync_provider *p, const uint32_t *handles,
               uint32_t count)
{
   (void)p;
   return host_sync_set(handles, NULL, count, true);
}

static int
provider_signal(struct util_sync_provider *p, const uint32_t *handles,
                uint32_t count)
{
   (void)p;
   return host_sync_set(handles, NULL, count, false);
}

static int
provider_timeline_signal(struct util_sync_provider *p, const uint32_t *handles,
                         uint64_t *points, uint32_t count)
{
   (void)p;
   return host_sync_set(handles, points, count, false);
}

static int
provider_timeline_wait(struct util_sync_provider *p, uint32_t *handles,
                       uint64_t *points, unsigned count, int64_t timeout,
                       unsigned flags, uint32_t *first)
{
   (void)p;
   return agx_win32_syncobj_timeline_wait(0, handles, points, count,
                                          timeout, flags, first);
}

static int
provider_query(struct util_sync_provider *p, uint32_t *handles,
               uint64_t *points, uint32_t count, uint32_t flags)
{
   int result = 0;
   (void)p;
   (void)flags;

   mtx_lock(&host.lock);
   for (uint32_t i = 0; i < count; ++i) {
      struct host_sync *sync = host_sync_get(handles[i]);
      if (sync)
         points[i] = sync->value;
      else
         result = -1;
   }
   mtx_unlock(&host.lock);
   return result ? fail(EINVAL) : 0;
}

static int
provider_transfer(struct util_sync_provider *p, uint32_t dst,
                  uint64_t dst_point, uint32_t src, uint64_t src_point,
                  uint32_t flags)
{
   (void)p;
   return agx_win32_syncobj_transfer(0, dst, dst_point, src, src_point,
                                     flags);
}

static void
provider_finalize(struct util_sync_provider *p)
{
   free(p);
}

static struct util_sync_provider *
provider_clone(struct util_sync_provider *p)
{
   (void)p;
   return agx_win32_sync_provider(0);
}

struct util_sync_provider *
agx_win32_sync_provider(int fd)
{
   struct util_sync_provider *p = calloc(1, sizeof(*p));
   (void)fd;
   if (!p)
      return NULL;

   *p = (struct util_sync_provider){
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
   return p;
}
