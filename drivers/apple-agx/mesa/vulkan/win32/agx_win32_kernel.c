/* The Asahi DRM calls of the driver, checked and translated to a memory
 * backend (agx_win32_backend.h). See agx_win32_kernel.h.
 *
 * A device token owns its BOs, one VM and its queues. Honeykrisp opens the GPU
 * twice, for the physical and for the logical device, and both give the same
 * addresses to their BOs. On Windows a process has one GPU address space, so a
 * VM only records its bindings until its first queue is created: then the
 * address ranges are reserved and the bindings are mapped. The physical
 * device never has a queue and never takes the address space; a second logical
 * device is refused while the first one lives. */
#include "agx_win32_kernel.h"
#include "agx_win32_backend.h"
#include "agx_win32_sync.h"
#include "agx_win32_vm.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c11/threads.h"
#include "drm-uapi/asahi_drm.h"
#include "util/os_time.h"
#include <sys/mman.h>

#define FIRST_TOKEN 1000
#define MAX_FILES   16
#define GIB         (1ull << 30)
#define VA_END      (512 * GIB)
/* Each repeated page is one call to the kernel. */
#define MAX_SINGLE_PAGES 1024u

const struct agx_win32_va_range agx_win32_va_ranges[AGX_WIN32_VA_COUNT] = {
   [AGX_WIN32_VA_LOW] = {4 * GIB, 0x10000},
   [AGX_WIN32_VA_PRINTF] = {64 * GIB, 0x100000},
   [AGX_WIN32_VA_SHADER] = {AGX_WIN32_USC_BASE,
                            4 * GIB - AGX_WIN32_USC_PRIVATE_TOP},
   [AGX_WIN32_VA_USER] = {128 * GIB, 128 * GIB},
};

struct kernel_bo {
   struct agx_win32_alloc *alloc; /* the entry is free when size is 0 */
   uint64_t size;
   void *map;
};

struct kernel_file {
   int token; /* 0: the entry is free */
   mtx_t lock;
   const struct agx_win32_backend *backend;
   struct agx_win32_device *device;
   struct agx_win32_info info;
   struct kernel_bo *bos;
   uint32_t bo_capacity;
   struct agx_win32_vm vm;
   bool has_vm;
   bool attached; /* the bindings are in the page tables */
   struct agx_win32_syncs *syncs; /* also knows whether the device is lost */
   uint32_t next_queue, next_object;
};

static struct kernel_file files[MAX_FILES];
static int next_token = FIRST_TOKEN;
static mtx_t files_lock;
static once_flag once = ONCE_FLAG_INIT;

static void
init(void)
{
   mtx_init(&files_lock, mtx_plain);
}

static int
finish(int error)
{
   if (!error)
      return 0;
   errno = error;
   return -1;
}

static struct kernel_file *
file_get(int token)
{
   struct kernel_file *file = NULL;

   call_once(&once, init);
   mtx_lock(&files_lock);
   for (unsigned i = 0; i < MAX_FILES && token >= FIRST_TOKEN; ++i)
      if (files[i].token == token)
         file = &files[i];
   mtx_unlock(&files_lock);
   return file;
}

/* Keeps the first failure whose outcome is unknown: nothing after it may rely
 * on the page tables or on the ownership of memory. */
static int
note(struct kernel_file *file, const char *what, int error)
{
   if (error)
      fprintf(stderr, "agx_win32: %s failed, errno %d%s\n", what, error,
              error == EIO ? ", the device is lost" : "");
   if (error == EIO)
      agx_win32_syncs_stop(file->syncs);
   return error;
}

struct agx_win32_syncs *
agx_win32_syncs_get(int fd)
{
   struct kernel_file *file = file_get(fd);
   return file ? file->syncs : NULL;
}

bool
agx_win32_lost(int fd)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   return !syncs || agx_win32_syncs_stopped(syncs);
}

int
agx_win32_fence_signal(int fd, uint64_t value)
{
   struct kernel_file *file = file_get(fd);
   return file ? file->backend->fence_signal(file->device, value) : EBADF;
}

int
agx_win32_open(void)
{
   const struct agx_win32_backend *backend = agx_win32_backend_select();
   struct kernel_file *file = NULL;
   int token = -1;

   if (!backend)
      return -1;

   call_once(&once, init);
   mtx_lock(&files_lock);
   for (unsigned i = 0; i < MAX_FILES && !file; ++i)
      if (!files[i].token)
         file = &files[i];
   if (file) {
      memset(file, 0, sizeof(*file));
      file->backend = backend;
      if (!backend->open(&file->device, &file->info)) {
         file->syncs = agx_win32_syncs_create(backend, file->device);
         if (file->syncs) {
            mtx_init(&file->lock, mtx_plain);
            /* Never reused, so a second close of one token finds nothing. */
            token = file->token = next_token++;
         } else {
            backend->close(file->device);
         }
      }
   }
   mtx_unlock(&files_lock);
   return token;
}

/* Address space first: no mapping may outlive the memory behind it. */
void
agx_win32_close(int fd)
{
   struct kernel_file *file = file_get(fd);
   if (!file)
      return;

   if (file->attached)
      note(file, "release of the address space",
           file->backend->release(file->device));
   for (uint32_t i = 0; i < file->bo_capacity; ++i)
      if (file->bos[i].size)
         note(file, "free", file->backend->free(file->device, file->bos[i].alloc));
   file->backend->close(file->device);
   agx_win32_syncs_destroy(file->syncs);
   free(file->bos);
   agx_win32_vm_finish(&file->vm);
   mtx_destroy(&file->lock);

   mtx_lock(&files_lock);
   file->token = 0;
   mtx_unlock(&files_lock);
}

static struct kernel_bo *
bo_get(struct kernel_file *file, uint32_t handle)
{
   return handle && handle < file->bo_capacity && file->bos[handle].size
             ? &file->bos[handle] : NULL;
}

/* An M1 (T8103, G13G B1) as drm_asahi_params_global. */
static int
get_params(struct kernel_file *file, struct drm_asahi_get_params *get)
{
   struct drm_asahi_params_global params = {
      .features = file->info.soft_faults ? DRM_ASAHI_FEATURE_SOFT_FAULTS : 0,
      .gpu_generation = 13,
      .gpu_variant = 'G',
      .gpu_revision = 0x11,
      .chip_id = 0x8103,
      .num_dies = 1,
      .num_clusters_total = 1,
      .num_cores_per_cluster = file->info.cores_per_cluster,
      .max_frequency_khz = 1278000,
      .core_masks[0] = file->info.core_mask,
      .vm_start = AGX_WIN32_PAGE,
      .vm_end = VA_END,
      .vm_kernel_min_size = 32 * GIB,
      .max_commands_per_submission = 1,
      .max_attachments = 16,
      .command_timestamp_frequency_hz = 1000000000,
   };

   if (get->param_group != 0)
      return EINVAL;
   if (get->size > sizeof(params))
      get->size = sizeof(params);
   memcpy((void *)(uintptr_t)get->pointer, &params, get->size);
   return 0;
}

static int
gem_create(struct kernel_file *file, struct drm_asahi_gem_create *create)
{
   uint32_t handle = 1;

   if (!create->size || create->size % AGX_WIN32_PAGE)
      return EINVAL;
   if (create->size > file->info.max_bo_size)
      return ENOMEM;

   while (handle < file->bo_capacity && file->bos[handle].size)
      ++handle;
   if (handle >= file->bo_capacity) {
      uint32_t capacity = file->bo_capacity ? file->bo_capacity * 2 : 256;
      struct kernel_bo *bos = realloc(file->bos, capacity * sizeof(*bos));
      if (!bos)
         return ENOMEM;
      memset(bos + file->bo_capacity, 0,
             (capacity - file->bo_capacity) * sizeof(*bos));
      file->bos = bos;
      file->bo_capacity = capacity;
   }

   struct kernel_bo bo = {.size = create->size};
   int error = file->backend->alloc(file->device, bo.size, &bo.alloc);
   if (error)
      return note(file, "allocation", error);
   file->bos[handle] = bo;
   create->handle = handle;
   return 0;
}

static int
map_binding(struct kernel_file *file, const struct agx_win32_binding *b)
{
   const struct agx_win32_va_range *shader =
      &agx_win32_va_ranges[AGX_WIN32_VA_SHADER];
   const bool execute = b->va >= shader->base && b->va < shader->base + shader->size;
   const uint64_t step = b->single_page ? AGX_WIN32_PAGE : b->size;
   int error = 0;

   for (uint64_t done = 0; done < b->size && !error; done += step)
      error = file->backend->map(file->device, file->bos[b->bo].alloc,
                                 b->va + done, b->offset, step, b->write, execute);
   return note(file, "map", error);
}

/* Removes what is bound in [va, va + size), of any BO. */
static int
unbind(struct kernel_file *file, uint64_t va, uint64_t size)
{
   const uint64_t end = va + size;
   int error = 0;

   if (!agx_win32_vm_reserve(&file->vm))
      return ENOMEM;
   for (uint32_t i = agx_win32_vm_find(&file->vm, va);
        file->attached && i < file->vm.count && file->vm.items[i].va < end && !error;
        ++i) {
      const struct agx_win32_binding *b = &file->vm.items[i];
      uint64_t from = b->va > va ? b->va : va;
      uint64_t to = b->va + b->size < end ? b->va + b->size : end;
      error = note(file, "unmap",
                   file->backend->unmap(file->device, from, to - from));
   }
   if (!error)
      agx_win32_vm_set(&file->vm, va, size, NULL);
   return error;
}

static int
gem_close(struct kernel_file *file, const struct drm_gem_close *close)
{
   struct kernel_bo *bo = bo_get(file, close->handle);
   int error = 0;

   if (!bo)
      return EINVAL;
   /* As DRM: the bindings of a closed BO go away with it. */
   for (uint32_t i = 0; i < file->vm.count && !error;) {
      const struct agx_win32_binding b = file->vm.items[i];
      if (b.bo == close->handle)
         error = unbind(file, b.va, b.size);
      else
         ++i;
   }
   /* Still mapped: keep the memory until the address space is released. */
   if (error)
      return error;

   struct agx_win32_alloc *alloc = bo->alloc;
   *bo = (struct kernel_bo){0};
   return note(file, "free", file->backend->free(file->device, alloc));
}

static bool
range_valid(uint64_t va, uint64_t size)
{
   for (unsigned i = 0; i < AGX_WIN32_VA_COUNT; ++i) {
      const struct agx_win32_va_range *r = &agx_win32_va_ranges[i];
      if (va >= r->base && size <= r->size && va - r->base <= r->size - size)
         return true;
   }
   return false;
}

static int
bind_one(struct kernel_file *file, const struct drm_asahi_gem_bind_op *op)
{
   const uint32_t known = DRM_ASAHI_BIND_UNBIND | DRM_ASAHI_BIND_READ |
                          DRM_ASAHI_BIND_WRITE | DRM_ASAHI_BIND_SINGLE_PAGE;

   if (!op->range || ((op->addr | op->range | op->offset) % AGX_WIN32_PAGE) ||
       (op->flags & ~known) || !range_valid(op->addr, op->range))
      return EINVAL;
   if (op->flags & DRM_ASAHI_BIND_UNBIND)
      return unbind(file, op->addr, op->range);

   const struct kernel_bo *bo = bo_get(file, op->handle);
   const struct agx_win32_binding binding = {
      .va = op->addr,
      .size = op->range,
      .offset = op->offset,
      .bo = op->handle,
      .write = op->flags & DRM_ASAHI_BIND_WRITE,
      .single_page = op->flags & DRM_ASAHI_BIND_SINGLE_PAGE,
   };
   const uint64_t used = binding.single_page ? AGX_WIN32_PAGE : op->range;

   if (!bo || !(op->flags & DRM_ASAHI_BIND_READ) || used > bo->size ||
       op->offset > bo->size - used)
      return EINVAL;
   if (binding.single_page && op->range / AGX_WIN32_PAGE > MAX_SINGLE_PAGES)
      return EOPNOTSUPP;
   if (!agx_win32_vm_reserve(&file->vm))
      return ENOMEM;

   if (file->attached) {
      int error = map_binding(file, &binding);
      if (error) {
         /* Repeated pages before the failed one are mapped but not recorded. */
         if (binding.single_page)
            agx_win32_syncs_stop(file->syncs);
         return error;
      }
   }
   agx_win32_vm_set(&file->vm, binding.va, binding.size, &binding);
   return 0;
}

static int
vm_bind(struct kernel_file *file, const struct drm_asahi_vm_bind *bind)
{
   const uint8_t *cursor = (const uint8_t *)(uintptr_t)bind->userptr;
   int error = 0;

   if (!file->has_vm || bind->vm_id != 1 ||
       bind->stride < sizeof(struct drm_asahi_gem_bind_op))
      return EINVAL;
   for (uint32_t i = 0; i < bind->num_binds && !error; ++i, cursor += bind->stride)
      error = bind_one(file, (const struct drm_asahi_gem_bind_op *)cursor);
   return error;
}

static int
queue_create(struct kernel_file *file, struct drm_asahi_queue_create *create)
{
   if (!file->has_vm || create->vm_id != 1 ||
       create->usc_exec_base != AGX_WIN32_USC_BASE)
      return EINVAL;

   if (!file->attached) {
      int error = note(file, "reservation of the address space",
                       file->backend->reserve(file->device));
      if (error)
         return error;
      file->attached = true;
      for (uint32_t i = 0; i < file->vm.count && !error; ++i)
         error = map_binding(file, &file->vm.items[i]);
      if (!error)
         error = note(file, "opening the queue", file->backend->queue_open(file->device));
      if (error) {
         /* Releasing the ranges removes what was mapped. */
         file->attached = false;
         note(file, "release of the address space",
              file->backend->release(file->device));
         return error;
      }
   }
   create->queue_id = ++file->next_queue;
   return 0;
}

static int
dispatch(struct kernel_file *file, unsigned long cmd, void *arg)
{
   switch ((int)cmd) {
   case DRM_IOCTL_ASAHI_GET_PARAMS:
      return get_params(file, arg);
   case DRM_IOCTL_ASAHI_GET_TIME:
      /* The CPU clock is not the GPU clock; the driver has the extensions
       * that would compare them switched off. */
      ((struct drm_asahi_get_time *)arg)->gpu_timestamp = os_time_get_nano();
      return 0;
   case DRM_IOCTL_ASAHI_VM_CREATE:
      if (file->has_vm)
         return ENOSPC;
      file->has_vm = true;
      ((struct drm_asahi_vm_create *)arg)->vm_id = 1;
      return 0;
   case DRM_IOCTL_ASAHI_VM_BIND:
      return vm_bind(file, arg);
   case DRM_IOCTL_ASAHI_GEM_CREATE:
      return gem_create(file, arg);
   case DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET: {
      struct drm_asahi_gem_mmap_offset *map = arg;
      map->offset = (uint64_t)map->handle * AGX_WIN32_PAGE;
      return bo_get(file, map->handle) ? 0 : EINVAL;
   }
   case DRM_IOCTL_ASAHI_GEM_BIND_OBJECT: {
      struct drm_asahi_gem_bind_object *bind = arg;
      if (bind->op == DRM_ASAHI_BIND_OBJECT_OP_BIND)
         bind->object_handle = ++file->next_object;
      return 0;
   }
   case DRM_IOCTL_ASAHI_QUEUE_CREATE:
      return queue_create(file, arg);
   case DRM_IOCTL_ASAHI_QUEUE_DESTROY:
      return 0; /* the address space stays with the token */
   case DRM_IOCTL_ASAHI_SUBMIT:
      return ENODEV; /* no backend can submit */
   case DRM_IOCTL_GEM_CLOSE:
      return gem_close(file, arg);
   default:
      return EINVAL;
   }
}

int
agx_win32_ioctl(int fd, unsigned long cmd, void *arg)
{
   struct kernel_file *file = file_get(fd);
   int error;

   if (!file)
      return finish(EBADF);
   mtx_lock(&file->lock);
   error = agx_win32_syncs_stopped(file->syncs) ? EIO : dispatch(file, cmd, arg);
   mtx_unlock(&file->lock);
   return finish(error);
}

void *
agx_win32_mmap(void *addr, size_t size, int prot, int flags, int fd,
               uint64_t offset)
{
   struct kernel_file *file = file_get(fd);
   void *address = MAP_FAILED;
   int error = EINVAL;
   (void)prot;

   if (file && !addr && !(flags & (MAP_FIXED | MAP_ANONYMOUS)) &&
       offset / AGX_WIN32_PAGE <= UINT32_MAX) {
      mtx_lock(&file->lock);
      struct kernel_bo *bo = bo_get(file, (uint32_t)(offset / AGX_WIN32_PAGE));
      if (agx_win32_syncs_stopped(file->syncs))
         error = EIO;
      else if (bo && size && size <= bo->size) {
         error = bo->map ? 0
                         : note(file, "CPU map",
                                file->backend->cpu_map(file->device, bo->alloc,
                                                       &bo->map));
         if (!error)
            address = bo->map;
      }
      mtx_unlock(&file->lock);
   }
   if (error)
      errno = error;
   return address;
}

int
agx_win32_munmap(void *addr, size_t size)
{
   /* The CPU mapping lives as long as the BO. */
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
   return finish(ENOSYS);
}

int
agx_win32_prime_handle_to_fd(int fd, uint32_t handle, uint32_t flags,
                             int *prime_fd)
{
   (void)fd;
   (void)handle;
   (void)flags;
   (void)prime_fd;
   return finish(ENOSYS);
}
