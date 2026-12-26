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
#include "agx_win32_inspect.h"
#include "agx_win32_judge.h"
#include "agx_win32_submit.h"
#include "agx_win32_sync.h"
#include "agx_win32_vm.h"

#include <errno.h>
#include <stdatomic.h>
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
   [AGX_WIN32_VA_QUEUE] = {64 * GIB + 0x100000, AGX_WIN32_SLOTS * AGX_WIN32_SLOT_SIZE},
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
   uint32_t next_queue;
   struct agx_win32_object *objects; /* the handle is the index + 1 */
   uint32_t object_count;

   /* Only with info.submit. A slot is free again when the fence has the value
    * of the job that used it. */
   struct agx_win32_alloc *slots;
   void *slots_map;
   uint64_t slot_values[AGX_WIN32_SLOTS], slots_token;
   uint64_t last_value; /* of the newest job */
   uint32_t next_slot;
   APPLE_AGX_G4_PRIVATE_LEASE leases[AGX_WIN32_SLOTS]; /* of renders; SceneId 0: none */
   struct agx_win32_judge *judge;

   bool inspect; /* AGX_VK_INSPECT=1 */
   uint32_t inspected, unchecked; /* jobs */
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
         file->inspect = agx_win32_backend_inspects();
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

/* The queue first, then the address space, then the memory behind it. The scenes
 * go away with the queue. */
static void
detach(struct kernel_file *file)
{
   file->attached = false;
   file->backend->queue_close(file->device);
   note(file, "release of the address space", file->backend->release(file->device));
   if (file->slots)
      note(file, "free", file->backend->free(file->device, file->slots));
   file->slots = NULL;
}

void
agx_win32_close(int fd)
{
   struct kernel_file *file = file_get(fd);
   if (!file)
      return;

   if (file->inspected)
      fprintf(stderr, "agx_win32: %u jobs inspected, %u of them not checked completely\n",
              file->inspected, file->unchecked);
   if (file->attached)
      detach(file);
   for (uint32_t i = 0; i < file->bo_capacity; ++i)
      if (file->bos[i].size)
         note(file, "free", file->backend->free(file->device, file->bos[i].alloc));
   file->backend->close(file->device);
   agx_win32_syncs_destroy(file->syncs);
   free(file->bos);
   free(file->objects);
   agx_win32_judge_destroy(file->judge);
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

/* Before a mapping goes away: no job may still use it. A shader can reach any
 * address, so that is every job. */
static int
wait_unused(struct kernel_file *file, uint64_t va, uint64_t size)
{
   const uint32_t i = agx_win32_vm_find(&file->vm, va);
   if (!file->attached || !file->last_value || i == file->vm.count ||
       file->vm.items[i].va >= va + size)
      return 0;
   return note(file, "the wait before an unmap",
               file->backend->fence_finish(file->device, file->last_value));
}

/* Removes what is bound in [va, va + size), of any BO. */
static int
unbind(struct kernel_file *file, uint64_t va, uint64_t size)
{
   const uint64_t end = va + size;

   if (!agx_win32_vm_reserve(&file->vm))
      return ENOMEM;
   int error = wait_unused(file, va, size);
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

   for (uint32_t i = 0; i < file->object_count; ++i)
      if (file->objects[i].bo == close->handle)
         file->objects[i].bo = 0;
   struct agx_win32_alloc *alloc = bo->alloc;
   *bo = (struct kernel_bo){0};
   return note(file, "free", file->backend->free(file->device, alloc));
}

static bool
range_valid(uint64_t va, uint64_t size)
{
   for (unsigned i = 0; i < AGX_WIN32_VA_QUEUE; ++i) {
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
      int error = wait_unused(file, binding.va, binding.size);
      if (!error)
         error = map_binding(file, &binding);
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
create_slots(struct kernel_file *file)
{
   const struct agx_win32_va_range *range = &agx_win32_va_ranges[AGX_WIN32_VA_QUEUE];
   int error = file->backend->alloc(file->device, range->size, &file->slots);
   if (!error)
      error = file->backend->cpu_map(file->device, file->slots, &file->slots_map);
   if (!error)
      error = file->backend->map(file->device, file->slots, range->base, 0, range->size,
                                 true, false);
   return error;
}

/* Everything that is mapped, because a shader may use any address. The KMD
 * proves whole allocations at 64 KiB addresses; what does not fit that is
 * refused, not assumed. */
static int
list_extents(struct kernel_file *file, struct agx_win32_job *job)
{
   job->extents = malloc((file->vm.count + 1) * sizeof(*job->extents));
   if (!job->extents)
      return ENOMEM;
   job->extents[job->extent_count++] = (struct agx_win32_extent){
      file->slots, agx_win32_va_ranges[AGX_WIN32_VA_QUEUE].base,
      agx_win32_va_ranges[AGX_WIN32_VA_QUEUE].size, true, &file->slots_token};

   for (uint32_t i = 0; i < file->vm.count;) {
      struct agx_win32_binding *first = &file->vm.items[i];
      const struct kernel_bo *bo = &file->bos[first->bo];
      bool write;
      const uint64_t size = agx_win32_vm_run(&file->vm, &i, &write);
      if (size != bo->size || first->va % 0x10000) {
         fprintf(stderr, "agx_win32: the mapping at 0x%llx cannot be proven\n",
                 (unsigned long long)first->va);
         return EINVAL;
      }
      job->extents[job->extent_count++] =
         (struct agx_win32_extent){bo->alloc, first->va, size, write, &first->token};
   }
   return 0;
}

/* Gives back the scenes of the jobs that are done. */
static int
release_scenes(struct kernel_file *file)
{
   uint64_t done = 0;
   int error = 0;

   for (uint32_t i = 0; i < AGX_WIN32_SLOTS && !error; ++i) {
      if (!file->leases[i].SceneId)
         continue;
      if (!done)
         error = file->backend->fence_done(file->device, &done);
      if (error || file->slot_values[i] > done)
         continue;
      error = file->backend->scene_release(file->device, &file->leases[i]);
      if (!error)
         file->leases[i] = (APPLE_AGX_G4_PRIVATE_LEASE){0};
   }
   return note(file, "the return of a scene", error);
}

/* The KMD has a limited number of scenes for a process. When it refuses, the
 * oldest render that has one is waited for, and at last every job. */
static int
acquire_scene(struct kernel_file *file, const APPLE_AGX_G4_NATIVE_RENDER *render,
              struct agx_win32_scene *scene)
{
   for (bool idle = !file->last_value;;) {
      int error = file->backend->scene_acquire(file->device, render, scene);
      if ((error != ENOMEM && error != EBUSY) || idle)
         return note(file, "the scene of a render", error);

      uint64_t oldest = file->last_value;
      for (uint32_t i = 0; i < AGX_WIN32_SLOTS; ++i)
         if (file->leases[i].SceneId && file->slot_values[i] < oldest)
            oldest = file->slot_values[i];
      idle = oldest == file->last_value;
      error = note(file, "the wait for a scene",
                   file->backend->fence_finish(file->device, oldest));
      if (!error)
         error = release_scenes(file);
      if (error)
         return error;
   }
}

/* The point of a sync operation; 0 is a binary object. */
static int
sync_point(const struct drm_asahi_sync *sync, uint64_t *point)
{
   const bool timeline = sync->sync_type == DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ;
   *point = timeline ? sync->timeline_value : 0;
   return timeline ? (*point ? 0 : EINVAL)
                   : (sync->sync_type == DRM_ASAHI_SYNC_SYNCOBJ ? 0 : EINVAL);
}

/* The mappings of the job are proven. */
static int
submit_render(struct kernel_file *file, struct agx_win32_job *job,
              struct agx_win32_render *render, uint64_t *value,
              APPLE_AGX_G4_PRIVATE_LEASE *lease)
{
   struct agx_win32_scene scene;
   if (!file->info.free_depth && agx_win32_needs_free_depth(render)) {
      fprintf(stderr, "agx_win32: a render with stencil alone, or with a depth buffer of "
                      "another size; this KMD takes neither\n");
      return EOPNOTSUPP;
   }

   int error = acquire_scene(file, &render->render, &scene);
   if (error)
      return error;

   error = agx_win32_compose_render(render, job->command_va, &scene);
   if (!error)
      error = agx_win32_judge_render(&file->judge, &file->vm, &scene, job);
   if (!error)
      error = file->backend->submit(file->device, job, value);
   if (!error)
      *lease = scene.lease;
   else if (error != EIO && /* else the job may use it */
            file->backend->scene_release(file->device, &scene.lease))
      error = EIO;
   return error;
}

static const void *
cpu_view(void *context, uint32_t handle)
{
   const struct kernel_bo *bo = bo_get(context, handle);
   return bo ? bo->map : NULL;
}

/* EINVAL for a job that could hang the GPU. One that cannot be judged goes on. */
static int
inspect(struct kernel_file *file, const struct agx_win32_render *render, uint64_t stream)
{
   if (!file->inspect)
      return 0;

   uint64_t done;
   const struct agx_win32_inspector inspector = {
      .vm = &file->vm, .view = cpu_view, .context = file,
      .settled = !file->backend->fence_done(file->device, &done) && done >= file->last_value};
   int error;
   if (render) {
      struct drm_asahi_cmd_render command;
      static_assert(sizeof(command) == sizeof(render->render), "the same struct");
      memcpy(&command, &render->render, sizeof(command));
      error = agx_win32_inspect_render(&inspector, &command);
   } else {
      error = agx_win32_inspect_compute(&inspector, stream);
   }
   ++file->inspected;
   file->unchecked += error == EAGAIN;
   return error == EAGAIN ? 0 : error;
}

/* One command. What it waits for is either reached or an earlier job
 * of the same context, which Windows and the firmware run first. */
static int
submit(struct kernel_file *file, const struct drm_asahi_submit *submit)
{
   if (!file->info.submit || !file->attached)
      return ENODEV;
   if (submit->flags || !submit->queue_id || submit->queue_id > file->next_queue)
      return EINVAL;

   const struct drm_asahi_sync *syncs =
      (const struct drm_asahi_sync *)(uintptr_t)submit->syncs;
   const uint64_t sync_count = (uint64_t)submit->in_sync_count + submit->out_sync_count;
   uint64_t point;
   int error = 0;
   for (uint64_t i = 0; i < sync_count && !error; ++i) {
      error = sync_point(&syncs[i], &point);
      if (!error)
         error = i < submit->in_sync_count
                    ? agx_win32_syncs_submitted(file->syncs, syncs[i].handle, point)
                    : agx_win32_syncs_attachable(file->syncs, syncs[i].handle);
   }
   if (error)
      return note(file, "the sync objects of a submission", error);

   const uint32_t slot = file->next_slot;
   const uint64_t offset = (uint64_t)slot * AGX_WIN32_SLOT_SIZE;
   const struct drm_asahi_cmd_header *header =
      (const struct drm_asahi_cmd_header *)(uintptr_t)submit->cmdbuf;
   const bool is_render = file->info.render && submit->cmdbuf_size >= sizeof(*header) &&
                          header->cmd_type != DRM_ASAHI_CMD_COMPUTE;
   APPLE_AGX_G4_COMPUTE_ENVELOPE envelope;
   struct agx_win32_render render;
   struct agx_win32_job job = {
      .command_va = agx_win32_va_ranges[AGX_WIN32_VA_QUEUE].base + offset};
   if (is_render) {
      error = agx_win32_read_render(submit, &file->vm, file->objects, file->object_count,
                                    &render);
      job.command_size = render.native_size;
      job.private_data = &render.envelope;
      job.private_size = sizeof(render.envelope.header) + render.native_size;
   } else {
      error = agx_win32_compose_compute(submit, &file->vm, file->objects, file->object_count,
                                        job.command_va, &envelope);
      job.command_size = sizeof(envelope.Native) + sizeof(envelope.Compute);
      job.private_data = &envelope;
      job.private_size = sizeof(envelope);
   }
   if (!error)
      error = inspect(file, is_render ? &render : NULL,
                      is_render ? 0 : envelope.Compute.CdmCtrlStreamBase);
   if (error)
      return note(file, "the translation of a command", error);
   error = note(file, "the wait for a command slot",
                file->backend->fence_finish(file->device, file->slot_values[slot]));
   if (!error)
      error = release_scenes(file); /* also that of this slot */
   if (error)
      return error;
   memcpy((uint8_t *)file->slots_map + offset,
          is_render ? (const void *)render.envelope.native : &envelope.Native,
          job.command_size);
   atomic_thread_fence(memory_order_seq_cst);

   uint64_t value = 0;
   error = list_extents(file, &job);
   if (!error)
      error = file->backend->prove(file->device, &job);
   if (!error)
      error = is_render ? submit_render(file, &job, &render, &value, &file->leases[slot])
                        : file->backend->submit(file->device, &job, &value);
   free(job.extents);
   if (error)
      return note(file, "submission", error);
   file->slot_values[slot] = file->last_value = value;
   file->next_slot = (slot + 1) % AGX_WIN32_SLOTS;

   /* The job runs: a point that cannot be attached would hang its waiters. */
   for (uint64_t i = submit->in_sync_count; i < sync_count; ++i) {
      sync_point(&syncs[i], &point);
      if (agx_win32_syncs_attach(file->syncs, syncs[i].handle, point, value))
         return note(file, "the signal of a submission", EIO);
   }
   return 0;
}

static int
bind_object(struct kernel_file *file, struct drm_asahi_gem_bind_object *bind)
{
   if (bind->op == DRM_ASAHI_BIND_OBJECT_OP_UNBIND) {
      if (!bind->object_handle || bind->object_handle > file->object_count)
         return EINVAL;
      file->objects[bind->object_handle - 1].bo = 0;
      return 0;
   }

   const struct kernel_bo *bo = bo_get(file, bind->handle);
   if (bind->op != DRM_ASAHI_BIND_OBJECT_OP_BIND || !bo || bind->range > bo->size ||
       bind->offset > bo->size - bind->range)
      return EINVAL;
   uint32_t i = 0;
   while (i < file->object_count && file->objects[i].bo)
      ++i;
   if (i == file->object_count) {
      void *objects = realloc(file->objects, (i + 1) * sizeof(*file->objects));
      if (!objects)
         return ENOMEM;
      file->objects = objects;
      file->object_count = i + 1;
   }
   file->objects[i] = (struct agx_win32_object){bind->handle, bind->offset, bind->range};
   bind->object_handle = i + 1;
   return 0;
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
      if (!error && file->info.submit)
         error = note(file, "the command slots", create_slots(file));
      if (error) {
         detach(file); /* releasing the ranges removes what was mapped */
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
   case DRM_IOCTL_ASAHI_GEM_BIND_OBJECT:
      return bind_object(file, arg);
   case DRM_IOCTL_ASAHI_QUEUE_CREATE:
      return queue_create(file, arg);
   case DRM_IOCTL_ASAHI_QUEUE_DESTROY:
      return 0; /* the address space stays with the token */
   case DRM_IOCTL_ASAHI_SUBMIT:
      return submit(file, arg);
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
