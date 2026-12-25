/* Kernel layer without a GPU (see agx_win32_kernel.h).
 *
 * It exists to build, link and load the driver, and to run the parts that need
 * no GPU: instance, enumeration, device and shader creation. A device is
 * offered only when AGX_VK_STUB_DEVICE=1, so this build can never be taken for
 * a working driver. Submission fails with ENODEV; it never reports work as
 * done. */
#include "agx_win32_kernel.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "c11/threads.h"
#include "drm-uapi/asahi_drm.h"
#include "util/os_time.h"
#include "util/u_sync_provider.h"
#include <sys/mman.h>

#define STUB_FD        1000
#define STUB_PAGE      16384u
#define STUB_MAX_BOS   65536u
#define STUB_MAX_SYNCS 65536u

struct stub_bo {
   void *memory;
   uint64_t size;
};

/* One monotonic value serves both kinds: a binary object is signalled when the
 * value is not zero, a timeline point when the value has reached it. */
struct stub_sync {
   bool used;
   uint64_t value;
};

static struct {
   mtx_t lock;
   cnd_t changed;
   struct stub_bo bos[STUB_MAX_BOS];
   struct stub_sync syncs[STUB_MAX_SYNCS];
   uint32_t next_vm, next_queue, next_object;
} stub;

static once_flag stub_once = ONCE_FLAG_INIT;

static void
stub_init(void)
{
   mtx_init(&stub.lock, mtx_plain);
   cnd_init(&stub.changed);
}

static int
fail(int error)
{
   errno = error;
   return -1;
}

int
agx_win32_open(void)
{
   char value[4];
   DWORD length =
      GetEnvironmentVariableA("AGX_VK_STUB_DEVICE", value, sizeof(value));
   if (length != 1 || value[0] != '1')
      return -1;

   call_once(&stub_once, stub_init);
   return STUB_FD;
}

void
agx_win32_close(int fd)
{
   /* The token owns nothing: BOs and fences are closed by handle. */
   (void)fd;
}

/* An M1 (T8103, G13G B1) in the terms of drm_asahi_params_global, with soft
 * faults off. The VA window is the 39 bits of our GPUVA space. */
static int
stub_get_params(struct drm_asahi_get_params *get)
{
   struct drm_asahi_params_global params = {
      .gpu_generation = 13,
      .gpu_variant = 'G',
      .gpu_revision = 0x11,
      .chip_id = 0x8103,
      .num_dies = 1,
      .num_clusters_total = 1,
      .num_cores_per_cluster = 8,
      .max_frequency_khz = 1278000,
      .core_masks[0] = 0xff,
      .vm_start = STUB_PAGE,
      .vm_end = 1ull << 39,
      .vm_kernel_min_size = 32ull << 30,
      .max_commands_per_submission = 1,
      .max_attachments = 16,
      .command_timestamp_frequency_hz = 1000000000,
   };

   if (get->param_group != 0)
      return fail(EINVAL);
   if (get->size > sizeof(params))
      get->size = sizeof(params);
   memcpy((void *)(uintptr_t)get->pointer, &params, get->size);
   return 0;
}

static int
stub_gem_create(struct drm_asahi_gem_create *create)
{
   if (!create->size || (create->size % STUB_PAGE))
      return fail(EINVAL);

   void *memory = VirtualAlloc(NULL, create->size, MEM_RESERVE | MEM_COMMIT,
                               PAGE_READWRITE);
   if (!memory)
      return fail(ENOMEM);

   mtx_lock(&stub.lock);
   uint32_t handle = 1;
   while (handle < STUB_MAX_BOS && stub.bos[handle].memory)
      ++handle;
   if (handle < STUB_MAX_BOS)
      stub.bos[handle] = (struct stub_bo){memory, create->size};
   mtx_unlock(&stub.lock);

   if (handle == STUB_MAX_BOS) {
      VirtualFree(memory, 0, MEM_RELEASE);
      return fail(ENOMEM);
   }
   create->handle = handle;
   return 0;
}

static int
stub_gem_close(const struct drm_gem_close *close)
{
   if (close->handle >= STUB_MAX_BOS)
      return fail(EINVAL);

   mtx_lock(&stub.lock);
   void *memory = stub.bos[close->handle].memory;
   stub.bos[close->handle] = (struct stub_bo){0};
   mtx_unlock(&stub.lock);

   if (!memory)
      return fail(EINVAL);
   VirtualFree(memory, 0, MEM_RELEASE);
   return 0;
}

static int
stub_vm_bind(const struct drm_asahi_vm_bind *bind)
{
   const uint8_t *cursor = (const uint8_t *)(uintptr_t)bind->userptr;

   for (uint32_t i = 0; i < bind->num_binds; ++i, cursor += bind->stride) {
      const struct drm_asahi_gem_bind_op *op =
         (const struct drm_asahi_gem_bind_op *)cursor;
      uint64_t end;

      if (!op->range || ((op->addr | op->range | op->offset) % STUB_PAGE) ||
          op->addr + op->range < op->addr || op->addr + op->range > 1ull << 39)
         return fail(EINVAL);
      if (op->flags & DRM_ASAHI_BIND_UNBIND)
         continue;

      if (op->handle >= STUB_MAX_BOS)
         return fail(EINVAL);
      mtx_lock(&stub.lock);
      uint64_t size = stub.bos[op->handle].size;
      mtx_unlock(&stub.lock);
      end = op->offset + ((op->flags & DRM_ASAHI_BIND_SINGLE_PAGE)
                             ? STUB_PAGE : op->range);
      if (end < op->offset || end > size)
         return fail(EINVAL);
   }
   return 0;
}

int
agx_win32_ioctl(int fd, unsigned long cmd, void *arg)
{
   if (fd != STUB_FD)
      return fail(EBADF);

   switch ((int)cmd) {
   case DRM_IOCTL_ASAHI_GET_PARAMS:
      return stub_get_params(arg);
   case DRM_IOCTL_ASAHI_GET_TIME:
      ((struct drm_asahi_get_time *)arg)->gpu_timestamp = os_time_get_nano();
      return 0;
   case DRM_IOCTL_ASAHI_VM_CREATE:
      ((struct drm_asahi_vm_create *)arg)->vm_id =
         InterlockedIncrement((LONG *)&stub.next_vm);
      return 0;
   case DRM_IOCTL_ASAHI_VM_DESTROY:
      return 0;
   case DRM_IOCTL_ASAHI_VM_BIND:
      return stub_vm_bind(arg);
   case DRM_IOCTL_ASAHI_GEM_CREATE:
      return stub_gem_create(arg);
   case DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET: {
      struct drm_asahi_gem_mmap_offset *map = arg;
      map->offset = (uint64_t)map->handle * STUB_PAGE;
      return 0;
   }
   case DRM_IOCTL_ASAHI_GEM_BIND_OBJECT: {
      struct drm_asahi_gem_bind_object *bind = arg;
      if (bind->op == DRM_ASAHI_BIND_OBJECT_OP_BIND)
         bind->object_handle = InterlockedIncrement((LONG *)&stub.next_object);
      return 0;
   }
   case DRM_IOCTL_ASAHI_QUEUE_CREATE:
      ((struct drm_asahi_queue_create *)arg)->queue_id =
         InterlockedIncrement((LONG *)&stub.next_queue);
      return 0;
   case DRM_IOCTL_ASAHI_QUEUE_DESTROY:
      return 0;
   case DRM_IOCTL_ASAHI_SUBMIT:
      return fail(ENODEV);
   case DRM_IOCTL_GEM_CLOSE:
      return stub_gem_close(arg);
   default:
      return fail(EINVAL);
   }
}

void *
agx_win32_mmap(void *addr, size_t size, int prot, int flags, int fd,
               uint64_t offset)
{
   uint64_t handle = offset / STUB_PAGE;
   (void)prot;

   if (fd != STUB_FD || addr || (flags & (MAP_FIXED | MAP_ANONYMOUS)) ||
       handle >= STUB_MAX_BOS) {
      errno = EINVAL;
      return MAP_FAILED;
   }

   mtx_lock(&stub.lock);
   struct stub_bo bo = stub.bos[handle];
   mtx_unlock(&stub.lock);
   if (!bo.memory || size > bo.size) {
      errno = EINVAL;
      return MAP_FAILED;
   }
   return bo.memory;
}

int
agx_win32_munmap(void *addr, size_t size)
{
   /* The mapping is the BO itself and lives until GEM_CLOSE. */
   (void)addr;
   (void)size;
   return 0;
}

int
agx_win32_prime_fd_to_handle(int fd, int prime_fd, uint32_t *handle)
{
   (void)fd;
   (void)prime_fd;
   (void)handle;
   return fail(ENOSYS);
}

int
agx_win32_prime_handle_to_fd(int fd, uint32_t handle, uint32_t flags,
                             int *prime_fd)
{
   (void)fd;
   (void)handle;
   (void)flags;
   (void)prime_fd;
   return fail(ENOSYS);
}

/* Caller holds the lock. */
static struct stub_sync *
stub_sync_get(uint32_t handle)
{
   return handle && handle < STUB_MAX_SYNCS && stub.syncs[handle].used
             ? &stub.syncs[handle] : NULL;
}

int
agx_win32_syncobj_create(int fd, uint32_t flags, uint32_t *handle)
{
   uint32_t i;

   if (fd != STUB_FD)
      return fail(EBADF);
   mtx_lock(&stub.lock);
   for (i = 1; i < STUB_MAX_SYNCS && stub.syncs[i].used; ++i)
      ;
   if (i < STUB_MAX_SYNCS)
      stub.syncs[i] =
         (struct stub_sync){true, (flags & DRM_SYNCOBJ_CREATE_SIGNALED) ? 1 : 0};
   mtx_unlock(&stub.lock);
   if (i == STUB_MAX_SYNCS)
      return fail(ENOMEM);
   *handle = i;
   return 0;
}

int
agx_win32_syncobj_destroy(int fd, uint32_t handle)
{
   (void)fd;
   mtx_lock(&stub.lock);
   struct stub_sync *sync = stub_sync_get(handle);
   if (sync)
      *sync = (struct stub_sync){0};
   mtx_unlock(&stub.lock);
   return sync ? 0 : fail(EINVAL);
}

/* points == NULL: signal the binary objects; reset sets them back to 0. */
static int
stub_sync_set(const uint32_t *handles, const uint64_t *points, uint32_t count,
              bool reset)
{
   int result = 0;

   mtx_lock(&stub.lock);
   for (uint32_t i = 0; i < count; ++i) {
      struct stub_sync *sync = stub_sync_get(handles[i]);
      uint64_t value = points && points[i] ? points[i] : 1;
      if (!sync)
         result = -1;
      else if (reset)
         sync->value = 0;
      else if (sync->value < value)
         sync->value = value;
   }
   cnd_broadcast(&stub.changed);
   mtx_unlock(&stub.lock);
   return result ? fail(EINVAL) : 0;
}

int
agx_win32_syncobj_timeline_signal(int fd, const uint32_t *handles,
                                  uint64_t *points, uint32_t count)
{
   (void)fd;
   return stub_sync_set(handles, points, count, false);
}

/* timeout_nsec is an absolute monotonic time, as in DRM. */
int
agx_win32_syncobj_timeline_wait(int fd, uint32_t *handles, uint64_t *points,
                                unsigned count, int64_t timeout_nsec,
                                unsigned flags, uint32_t *first_signaled)
{
   const bool all = flags & DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL;
   (void)fd;

   mtx_lock(&stub.lock);
   for (;;) {
      unsigned ready = 0;
      for (unsigned i = 0; i < count; ++i) {
         struct stub_sync *sync = stub_sync_get(handles[i]);
         uint64_t point = points && points[i] ? points[i] : 1;
         if (!sync) {
            mtx_unlock(&stub.lock);
            return fail(EINVAL);
         }
         if (sync->value >= point) {
            if (!ready && first_signaled)
               *first_signaled = i;
            ++ready;
         }
      }
      if (ready == count || (!all && ready)) {
         mtx_unlock(&stub.lock);
         return 0;
      }

      int64_t left = timeout_nsec - os_time_get_nano();
      if (left <= 0) {
         mtx_unlock(&stub.lock);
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
      cnd_timedwait(&stub.changed, &stub.lock, &until);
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
   mtx_lock(&stub.lock);
   struct stub_sync *from = stub_sync_get(src);
   bool ready = from && from->value >= (src_point ? src_point : 1);
   mtx_unlock(&stub.lock);
   return ready ? stub_sync_set(&dst, &dst_point, 1, false) : fail(EINVAL);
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
   return agx_win32_syncobj_create(STUB_FD, flags, handle);
}

static int
provider_destroy(struct util_sync_provider *p, uint32_t handle)
{
   (void)p;
   return agx_win32_syncobj_destroy(STUB_FD, handle);
}

static int
provider_handle_to_fd(struct util_sync_provider *p, uint32_t handle, int *fd)
{
   (void)p;
   return agx_win32_syncobj_export_sync_file(STUB_FD, handle, fd);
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
   return agx_win32_syncobj_timeline_wait(STUB_FD, handles, NULL, count,
                                          timeout, flags, first);
}

static int
provider_reset(struct util_sync_provider *p, const uint32_t *handles,
               uint32_t count)
{
   (void)p;
   return stub_sync_set(handles, NULL, count, true);
}

static int
provider_signal(struct util_sync_provider *p, const uint32_t *handles,
                uint32_t count)
{
   (void)p;
   return stub_sync_set(handles, NULL, count, false);
}

static int
provider_timeline_signal(struct util_sync_provider *p, const uint32_t *handles,
                         uint64_t *points, uint32_t count)
{
   (void)p;
   return stub_sync_set(handles, points, count, false);
}

static int
provider_timeline_wait(struct util_sync_provider *p, uint32_t *handles,
                       uint64_t *points, unsigned count, int64_t timeout,
                       unsigned flags, uint32_t *first)
{
   (void)p;
   return agx_win32_syncobj_timeline_wait(STUB_FD, handles, points, count,
                                          timeout, flags, first);
}

static int
provider_query(struct util_sync_provider *p, uint32_t *handles,
               uint64_t *points, uint32_t count, uint32_t flags)
{
   int result = 0;
   (void)p;
   (void)flags;

   mtx_lock(&stub.lock);
   for (uint32_t i = 0; i < count; ++i) {
      struct stub_sync *sync = stub_sync_get(handles[i]);
      if (sync)
         points[i] = sync->value;
      else
         result = -1;
   }
   mtx_unlock(&stub.lock);
   return result ? fail(EINVAL) : 0;
}

static int
provider_transfer(struct util_sync_provider *p, uint32_t dst,
                  uint64_t dst_point, uint32_t src, uint64_t src_point,
                  uint32_t flags)
{
   (void)p;
   return agx_win32_syncobj_transfer(STUB_FD, dst, dst_point, src, src_point,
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
   return agx_win32_sync_provider(STUB_FD);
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
