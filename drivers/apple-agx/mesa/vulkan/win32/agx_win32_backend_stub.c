/* A backend without a GPU: host memory for BOs, no page tables. It exists to
 * run the parts of the driver that need no GPU, and is offered only when
 * AGX_VK_DEVICE=stub. With AGX_VK_SUBMIT=compute it judges a job with the
 * parser of the kernel driver and calls it finished; nothing executes it.
 * Also holds the choice between the backends and the submit switch. */
#include "agx_win32_backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "agx_win32_submit.h"

const struct agx_win32_backend *
agx_win32_backend_select(void)
{
   char name[8];
   DWORD length = GetEnvironmentVariableA("AGX_VK_DEVICE", name, sizeof(name));

   if (length == 4 && !strcmp(name, "stub"))
      return &agx_win32_backend_stub;
   if (length == 4 && !strcmp(name, "wddm"))
      return &agx_win32_backend_wddm;
   return NULL;
}

enum agx_win32_submit_mode
agx_win32_backend_submit_mode(void)
{
   char mode[8];
   DWORD length = GetEnvironmentVariableA("AGX_VK_SUBMIT", mode, sizeof(mode));

   if (length == 7 && !strcmp(mode, "compute"))
      return AGX_WIN32_SUBMIT_COMPUTE;
   if (length == 5 && !strcmp(mode, "check"))
      return AGX_WIN32_SUBMIT_CHECK;
   return AGX_WIN32_SUBMIT_NONE;
}

struct agx_win32_device {
   volatile LONG64 fence;
   enum agx_win32_submit_mode mode;
};

static int
stub_open(struct agx_win32_device **device, struct agx_win32_info *info)
{
   *device = calloc(1, sizeof(**device));
   if (!*device)
      return ENOMEM;
   (*device)->mode = agx_win32_backend_submit_mode();
   *info = (struct agx_win32_info){
      .cores_per_cluster = 8,
      .core_mask = 0xff,
      .max_bo_size = 1ull << 32,
      .submit = (*device)->mode != AGX_WIN32_SUBMIT_NONE,
   };
   return 0;
}

static void
stub_close(struct agx_win32_device *device)
{
   free(device);
}

static int
stub_alloc(struct agx_win32_device *device, uint64_t size,
           struct agx_win32_alloc **alloc)
{
   (void)device;
   *alloc = VirtualAlloc(NULL, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
   return *alloc ? 0 : ENOMEM;
}

static int
stub_free(struct agx_win32_device *device, struct agx_win32_alloc *alloc)
{
   (void)device;
   return VirtualFree(alloc, 0, MEM_RELEASE) ? 0 : EIO;
}

static int
stub_cpu_map(struct agx_win32_device *device, struct agx_win32_alloc *alloc,
             void **address)
{
   (void)device;
   *address = alloc;
   return 0;
}

/* One owner in the process, as with the real address space. */
static volatile LONG owned;

static int
stub_reserve(struct agx_win32_device *device)
{
   (void)device;
   return InterlockedCompareExchange(&owned, 1, 0) ? EBUSY : 0;
}

static int
stub_release(struct agx_win32_device *device)
{
   (void)device;
   InterlockedExchange(&owned, 0);
   return 0;
}

static int
stub_map(struct agx_win32_device *device, struct agx_win32_alloc *alloc,
         uint64_t va, uint64_t offset, uint64_t size, bool write, bool execute)
{
   (void)device, (void)alloc, (void)va, (void)offset, (void)size;
   (void)write, (void)execute;
   return 0;
}

static int
stub_ready(struct agx_win32_device *device)
{
   (void)device;
   return 0;
}

static int
stub_fence_done(struct agx_win32_device *device, uint64_t *value)
{
   *value = (uint64_t)ReadAcquire64(&device->fence);
   return 0;
}

static int
stub_fence_wait(struct agx_win32_device *device, uint64_t value, void *event)
{
   /* A job is finished before its value is known, so no wait is ever open. */
   return (uint64_t)ReadAcquire64(&device->fence) >= value && SetEvent(event) ? 0 : EIO;
}

static int
stub_fence_signal(struct agx_win32_device *device, uint64_t value)
{
   (void)device, (void)value;
   return ENODEV;
}

static void
stub_queue_close(struct agx_win32_device *device)
{
   (void)device;
}

static int
stub_access(void *context, unsigned long long va, unsigned bytes, int write,
            APPLE_AGX_G4_ACCESS_KIND kind, unsigned ordinal)
{
   const struct agx_win32_job *job = context;
   uint64_t next = va;
   (void)kind, (void)ordinal;

   for (uint32_t i = 0; i < job->extent_count && next < va + bytes;) {
      const struct agx_win32_extent *e = &job->extents[i++];
      if (next >= e->va && next - e->va < e->size && (e->write || !write)) {
         next = e->va + e->size;
         i = 0;
      }
   }
   return next >= va + bytes;
}

/* The form the compute jobs of the other drivers have: first a barrier that drops
 * old shaders and descriptors from the USC caches, and an end right before the
 * terminate. The end of a stream with links is only a limit. */
static bool
stub_stream_valid(const struct agx_win32_job *job, uint64_t base, uint64_t end)
{
   for (uint32_t i = 0; i < job->extent_count; ++i) {
      const struct agx_win32_extent *e = &job->extents[i];
      if (base < e->va || base - e->va >= e->size)
         continue;
      const uint8_t *stream = (const uint8_t *)e->alloc + (base - e->va);
      const uint64_t size = end - base, left = e->va + e->size - base;
      uint32_t first = 0, last[2] = {0};
      if (left < sizeof(first))
         return false;
      memcpy(&first, stream, sizeof(first));
      if (first != 0x60000168)
         return false;
      if (size == 0x10000 || size == left)
         return true;
      if (left - size < sizeof(last))
         return false;
      memcpy(last, stream + size, sizeof(last));
      return last[0] == 0x40000000 && !last[1];
   }
   return false;
}

static int
stub_submit(struct agx_win32_device *device, const struct agx_win32_job *job,
            uint64_t *value)
{
   APPLE_AGX_G4_COMPUTE_VIEW view;
   APPLE_AGX_G4_FAILURE failure;
   const int result = AppleAgxG4ParseComputeFlagsEx(
      job->private_data, job->private_size, job->private_size, job->command_va,
      job->command_size, AGX_WIN32_PREEMPT_BYTES, 0, stub_access, (void *)job, &view,
      &failure);
   if (result != AppleAgxG4ParseOk) {
      fprintf(stderr, "agx_stub: the kernel driver would refuse the job: parse %d "
                      "access %u.%u at 0x%llx, 0x%x bytes, write %u\n",
              result, failure.Subsite, failure.Kind, failure.Va, failure.Bytes,
              failure.Write);
      return EINVAL;
   }
   if (!stub_stream_valid(job, view.Compute.CdmCtrlStreamBase, view.Compute.CdmCtrlStreamEnd)) {
      fprintf(stderr, "agx_stub: the stream has no start barrier or a wrong end\n");
      return EINVAL;
   }
   if (device->mode != AGX_WIN32_SUBMIT_COMPUTE) {
      fprintf(stderr, "agx_stub: " AGX_WIN32_CHECKED "\n");
      return ENODEV;
   }
   *value = (uint64_t)InterlockedIncrement64(&device->fence);
   return 0;
}

static int
stub_fence_finish(struct agx_win32_device *device, uint64_t value)
{
   return (uint64_t)ReadAcquire64(&device->fence) >= value ? 0 : EIO;
}

static int
stub_unmap(struct agx_win32_device *device, uint64_t va, uint64_t size)
{
   (void)device, (void)va, (void)size;
   return 0;
}

const struct agx_win32_backend agx_win32_backend_stub = {
   .open = stub_open,
   .close = stub_close,
   .alloc = stub_alloc,
   .free = stub_free,
   .cpu_map = stub_cpu_map,
   .reserve = stub_reserve,
   .release = stub_release,
   .map = stub_map,
   .unmap = stub_unmap,
   .queue_open = stub_ready,
   .queue_close = stub_queue_close,
   .submit = stub_submit,
   .fence_finish = stub_fence_finish,
   .fence_done = stub_fence_done,
   .fence_wait = stub_fence_wait,
   .fence_signal = stub_fence_signal,
   .check = stub_ready,
};
