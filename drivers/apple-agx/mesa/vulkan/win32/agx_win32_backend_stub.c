/* A backend without a GPU: host memory for BOs, no page tables. It exists to
 * run the parts of the driver that need no GPU, and is offered only when
 * AGX_VK_DEVICE=stub. Also holds the choice between the backends. */
#include "agx_win32_backend.h"

#include <errno.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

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

static int
stub_open(struct agx_win32_device **device, struct agx_win32_info *info)
{
   *device = NULL;
   *info = (struct agx_win32_info){
      .cores_per_cluster = 8,
      .core_mask = 0xff,
      .max_bo_size = 1ull << 32,
   };
   return 0;
}

static void
stub_close(struct agx_win32_device *device)
{
   (void)device;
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

/* The stub has no fence: nothing is ever submitted, so no sync object waits for
 * one. */
static int
stub_ready(struct agx_win32_device *device)
{
   (void)device;
   return 0;
}

static int
stub_fence_done(struct agx_win32_device *device, uint64_t *value)
{
   (void)device;
   *value = 0;
   return 0;
}

static int
stub_fence_wait(struct agx_win32_device *device, uint64_t value, void *event)
{
   (void)device, (void)value, (void)event;
   return ENODEV;
}

static int
stub_fence_signal(struct agx_win32_device *device, uint64_t value)
{
   (void)device, (void)value;
   return ENODEV;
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
   .fence_done = stub_fence_done,
   .fence_wait = stub_fence_wait,
   .fence_signal = stub_fence_signal,
   .check = stub_ready,
};
