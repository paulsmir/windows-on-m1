/* Drives the kernel layer directly, without Vulkan and its BO cache:
 *
 *   kernel_smoke.exe stub|wddm [cycles]
 *
 * Every cycle creates, maps, writes, binds, rebinds, reads back and closes real
 * BOs. The memory the process uses on the adapters must be the same before and
 * after. A thread then signals the fence of the device from the CPU, as the GPU
 * will after a submission, and waits for it must end. Nothing is submitted. Exit code 0 = all passed. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agx_win32_backend.h"
#include "agx_win32_backend_wddm.h"
#include "agx_win32_kernel.h"
#include "agx_win32_sync.h"
#include "util/os_time.h"
#include "drm-uapi/asahi_drm.h"
#include <sys/mman.h>

#define CHECK(condition)                                                       \
   do {                                                                        \
      if (!(condition)) {                                                      \
         printf("FAIL line %d: %s (errno %d)\n", __LINE__, #condition, errno); \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

#define PAGE      AGX_WIN32_PAGE
#define USER_BASE (128ull << 30)
#define SHADOW    (64ull << 30)
#define READ      DRM_ASAHI_BIND_READ
#define WRITE     DRM_ASAHI_BIND_WRITE

static uint32_t
create(int fd, uint64_t size)
{
   struct drm_asahi_gem_create args = {.size = size};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_CREATE, &args));
   return args.handle;
}

static void
close_bo(int fd, uint32_t handle)
{
   struct drm_gem_close args = {.handle = handle};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &args));
}

static uint32_t *
map(int fd, uint32_t handle, uint64_t size)
{
   struct drm_asahi_gem_mmap_offset args = {.handle = handle};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_MMAP_OFFSET, &args));
   void *address = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, args.offset);
   CHECK(address != MAP_FAILED);
   return address;
}

static int
bind(int fd, uint32_t handle, uint64_t va, uint64_t offset, uint64_t size,
     uint32_t flags)
{
   struct drm_asahi_gem_bind_op op = {
      .flags = flags, .handle = handle, .offset = offset, .range = size, .addr = va};
   struct drm_asahi_vm_bind args = {
      .vm_id = 1, .num_binds = 1, .stride = sizeof(op), .userptr = (uintptr_t)&op};
   return agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_BIND, &args);
}

static int
open_vm(void)
{
   struct drm_asahi_vm_create vm = {0};
   int fd = agx_win32_open();
   CHECK(fd >= 0);
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_CREATE, &vm) && vm.vm_id == 1);
   return fd;
}

static int
queue(int fd)
{
   struct drm_asahi_queue_create args = {
      .vm_id = 1, .usc_exec_base = AGX_WIN32_USC_BASE};
   return agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_QUEUE_CREATE, &args);
}

/* What this process uses on all adapters, in both segment groups. */
static uint64_t
usage(void)
{
   HMODULE gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
   PFND3DKMT_ENUMADAPTERS2 enumerate =
      (PFND3DKMT_ENUMADAPTERS2)GetProcAddress(gdi, "D3DKMTEnumAdapters2");
   PFND3DKMT_QUERYVIDEOMEMORYINFO query =
      (PFND3DKMT_QUERYVIDEOMEMORYINFO)GetProcAddress(gdi, "D3DKMTQueryVideoMemoryInfo");
   PFND3DKMT_CLOSEADAPTER close_adapter =
      (PFND3DKMT_CLOSEADAPTER)GetProcAddress(gdi, "D3DKMTCloseAdapter");
   D3DKMT_ADAPTERINFO adapters[MAX_ENUM_ADAPTERS] = {0};
   D3DKMT_ENUMADAPTERS2 list = {MAX_ENUM_ADAPTERS, adapters};
   uint64_t total = 0;

   CHECK(enumerate && query && close_adapter && enumerate(&list) >= 0);
   for (ULONG i = 0; i < list.NumAdapters; ++i) {
      for (int group = 0; group < 2; ++group) {
         D3DKMT_QUERYVIDEOMEMORYINFO info = {
            .hAdapter = adapters[i].hAdapter,
            .MemorySegmentGroup = (D3DKMT_MEMORY_SEGMENT_GROUP)group};
         if (query(&info) >= 0)
            total += info.CurrentUsage;
      }
      D3DKMT_CLOSEADAPTER args = {adapters[i].hAdapter};
      (void)close_adapter(&args);
   }
   return total;
}

/* The kernel may destroy an allocation a little later than the call. */
static uint64_t
usage_settled(uint64_t limit)
{
   uint64_t now = usage();
   for (int i = 0; i < 50 && now > limit; ++i) {
      Sleep(100);
      now = usage();
   }
   return now;
}

static void
cycle(int fd, unsigned i)
{
   static const uint32_t pages[] = {1, 4, 16, 3, 64};
   const uint64_t size = (uint64_t)pages[i % 5] * PAGE;
   const uint64_t va = USER_BASE + (uint64_t)(i % 64) * (4u << 20);
   const uint32_t last = (uint32_t)(size / 4) - 1;

   uint32_t a = create(fd, size), b = create(fd, size);
   uint32_t *pa = map(fd, a, size), *pb = map(fd, b, size);
   CHECK(pa != pb && !pa[0] && !pa[last] && !pb[0] && !pb[last]);
   for (uint32_t w = 0; w <= last; w += 1024) {
      pa[w] = i ^ w;
      pb[w] = ~(i ^ w);
   }
   CHECK(!bind(fd, a, va, 0, size, READ | WRITE));
   CHECK(!bind(fd, a, va + SHADOW, 0, size, READ));
   /* one page of b over the last page of a, as DRM allows */
   CHECK(!bind(fd, b, va + size - PAGE, 0, PAGE, READ | WRITE));
   CHECK(!bind(fd, 0, va, 0, PAGE, DRM_ASAHI_BIND_UNBIND));
   CHECK(!bind(fd, a, AGX_WIN32_USC_BASE + AGX_WIN32_USC_FIRST, 0, PAGE, READ | WRITE));
   for (uint32_t w = 0; w <= last; w += 1024)
      CHECK(pa[w] == (i ^ w) && pb[w] == ~(i ^ w));
   close_bo(fd, a);
   CHECK(pb[0] == ~i);
   close_bo(fd, b);
}

static DWORD WINAPI
signal_later(void *fd)
{
   for (uint64_t value = 1; value <= 200; ++value) {
      Sleep(value % 50 ? 0 : 20);
      CHECK(!agx_win32_fence_signal((int)(intptr_t)fd, value));
   }
   return 0;
}

/* Sync objects over the real monitored fence. */
static void
fence(int fd)
{
   struct agx_win32_syncs *syncs = agx_win32_syncs_get(fd);
   uint32_t timeline, binary;
   uint64_t point;
   CHECK(!agx_win32_syncobj_create(fd, 0, &timeline));
   CHECK(!agx_win32_syncobj_create(fd, 0, &binary));
   for (point = 1; point <= 200; ++point)
      CHECK(!agx_win32_syncs_attach(syncs, timeline, point, point));
   CHECK(!agx_win32_syncobj_transfer(fd, binary, 0, timeline, 200, 0));
   point = 1;
   CHECK(agx_win32_syncobj_timeline_wait(fd, &timeline, &point, 1,
                                         os_time_get_nano() + 50000000, 0, NULL) == -1 &&
         errno == ETIME);

   HANDLE thread = CreateThread(NULL, 0, signal_later, (void *)(intptr_t)fd, 0, NULL);
   CHECK(thread);
   const int64_t start = os_time_get_nano(), limit = start + 10000000000ll;
   for (point = 1; point <= 200; ++point)
      CHECK(!agx_win32_syncobj_timeline_wait(fd, &timeline, &point, 1, limit, 0, NULL));
   CHECK(!agx_win32_syncobj_timeline_wait(fd, &binary, NULL, 1, limit, 0, NULL));
   printf("fence: 200 values in %lld ms\n",
          (long long)((os_time_get_nano() - start) / 1000000));
   CHECK(WaitForSingleObject(thread, 10000) == WAIT_OBJECT_0);
   CloseHandle(thread);
   CHECK(!agx_win32_syncobj_destroy(fd, timeline) && !agx_win32_syncobj_destroy(fd, binary));
}

int
main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   if (argc < 2 || (strcmp(argv[1], "stub") && strcmp(argv[1], "wddm"))) {
      printf("usage: kernel_smoke stub|wddm [cycles]\n");
      return 2;
   }
   const unsigned cycles = argc > 2 ? strtoul(argv[2], NULL, 0) : 1000;

   SetEnvironmentVariableA("AGX_VK_DEVICE", NULL);
   CHECK(agx_win32_open() == -1);
   SetEnvironmentVariableA("AGX_VK_DEVICE", argv[1]);
   printf("no switch: no device\n");
   const uint64_t before = usage();

   int physical = open_vm();
   struct drm_asahi_params_global params;
   struct drm_asahi_get_params get = {
      .pointer = (uintptr_t)&params, .size = sizeof(params)};
   CHECK(!agx_win32_ioctl(physical, DRM_IOCTL_ASAHI_GET_PARAMS, &get));
   printf("adapter: G%u%c cores %u mask 0x%x features 0x%llx\n",
          params.gpu_generation, params.gpu_variant, params.num_cores_per_cluster,
          (unsigned)params.core_masks[0], (unsigned long long)params.features);

   /* The layout of the driver: both devices bind the same addresses. */
   int logical = open_vm();
   uint32_t low[2];
   for (int i = 0; i < 2; ++i) {
      int fd = i ? logical : physical;
      low[i] = create(fd, PAGE);
      CHECK(!bind(fd, low[i], 1ull << 32, 0, PAGE, READ));
      CHECK(!bind(fd, low[i], 1ull << 36, 0, PAGE, READ | WRITE));
   }
   CHECK(!queue(logical));
   printf("address space: reserved and mapped\n");
   CHECK(queue(physical) == -1 && errno == EBUSY);
   printf("second owner of the address space: refused\n");

   CHECK(bind(logical, low[1], 0x10000, 0, PAGE, READ) == -1 && errno == EINVAL);
   CHECK(bind(logical, low[1], AGX_WIN32_USC_BASE + (4ull << 30) - PAGE, 0, PAGE,
              READ) == -1 && errno == EINVAL);
   struct drm_asahi_submit submit = {0};
   CHECK(agx_win32_ioctl(logical, DRM_IOCTL_ASAHI_SUBMIT, &submit) == -1 &&
         errno == ENODEV);
   printf("addresses outside the ranges and submits: refused\n");

   uint32_t large = create(logical, 64u << 20);
   uint32_t *words = map(logical, large, 64u << 20);
   CHECK(!bind(logical, large, USER_BASE + (1ull << 30), 0, 64u << 20, READ | WRITE));
   words[0] = words[(16u << 20) - 1] = 0x12345678;
   CHECK(words[(16u << 20) - 1] == 0x12345678);
   close_bo(logical, large);
   printf("64 MiB buffer: ok\n");

   ULONGLONG start = GetTickCount64();
   uint64_t early = 0;
   for (unsigned i = 0; i < cycles; ++i) {
      cycle(logical, i);
      if (i == cycles / 10)
         early = usage();
   }
   const ULONGLONG time = GetTickCount64() - start;
   const uint64_t late = usage_settled(early);
   printf("%u cycles in %llu ms, usage %llu then %llu\n", cycles, time,
          (unsigned long long)early,
          (unsigned long long)late);
   CHECK(late <= early);

   if (!strcmp(argv[1], "wddm"))
      fence(logical);
   agx_win32_close(logical);
   CHECK(!queue(physical));
   printf("address space: free again after close\n");
   agx_win32_close(physical);
   agx_win32_close(physical); /* a stale token */
   const uint64_t after = usage_settled(before);
   printf("usage before %llu, after %llu\n", (unsigned long long)before,
          (unsigned long long)after);
   CHECK(after <= before);
   printf("PASS\n");
   return 0;
}
