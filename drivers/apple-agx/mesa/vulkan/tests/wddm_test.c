/* Runs the kernel layer and its WDDM backend against a model of the D3DKMT
 * calls; no GPU and no real adapter is used.
 *
 * The model keeps the rules of the WDK headers: memory is used only when it is
 * resident and its paging fence was waited for, addresses are mapped only
 * inside reserved ranges, a range has one owner in the process. A random series
 * of binds, unbinds and closes must leave exactly the page table DRM would
 * have. The same series is then repeated with every single call failing once:
 * a refusal must change nothing, or stop the device, and never leak.
 *
 * Sync objects get a second series, compared with a plain list of all points
 * ever submitted, as DRM keeps them. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agx_win32_backend.h"
#include "agx_win32_backend_wddm.h"
#include "agx_win32_kernel.h"
#include "agx_win32_sync.h"
#include "drm-uapi/drm.h"
#include "drm-uapi/asahi_drm.h"
#include "render_win32_transport.h"
#include "util/os_time.h"
#include "util/u_sync_provider.h"
#include <sys/mman.h>

#define CHECK(condition)                                                       \
   do {                                                                        \
      if (!(condition)) {                                                      \
         printf("FAIL line %d: %s (seed %u, failing call %u %s, errno %d)\n",  \
                __LINE__, #condition, seed, fail_at, failed, errno);           \
         exit(1);                                                              \
      }                                                                        \
   } while (0)

#define PAGE       AGX_WIN32_PAGE
#define PENDING    ((NTSTATUS)0x103)
#define REFUSED    ((NTSTATUS)0xc000000dL)
#define NO_MEMORY_ ((NTSTATUS)0xc0000017L)
#define ADAPTER    0x100u /* + 0 software, 1 foreign, 2 ours */

static unsigned seed, calls, fail_at;
static const char *failed = "";
static bool destroy_failed;
static NTSTATUS fail_status;

/* The model */
static struct {
   int adapters, devices, queues;
   struct { bool used, resident, locked; uint64_t size, ready; void *data; } allocs[128];
   struct { uint64_t base, size; } ranges[8];
   struct { uint64_t va, offset; unsigned alloc; bool write, execute; } pages[4096];
   unsigned page_count;
   uint64_t issued;
   volatile LONG64 done;
   int fences;
   volatile LONG64 fence;  /* the monitored fence of the device */
   struct { uint64_t value; HANDLE event; } waits[64];
   unsigned wait_count;
   bool finish_waits;      /* the GPU reaches every value somebody waits for */
   D3DKMT_DEVICEEXECUTION_STATE state;
   AGX_WIN32_DEVICE_INFO info;
} model;

static bool
inject(const char *name, bool destroys)
{
   if (++calls != fail_at)
      return false;
   failed = name;
   destroy_failed = destroys;
   return true;
}
#define INJECT(name, destroys)                                                 \
   if (inject(name, destroys))                                                 \
      return fail_status

static NTSTATUS APIENTRY
EnumAdapters2(const D3DKMT_ENUMADAPTERS2 *constant)
{
   D3DKMT_ENUMADAPTERS2 *args = (D3DKMT_ENUMADAPTERS2 *)constant; /* in and out */
   INJECT("EnumAdapters2", false);
   CHECK(args->NumAdapters >= 3);
   for (unsigned i = 0; i < 3; ++i)
      args->pAdapters[i].hAdapter = ADAPTER + i;
   args->NumAdapters = 3;
   model.adapters += 3;
   return 0;
}

static NTSTATUS APIENTRY
CloseAdapter(const D3DKMT_CLOSEADAPTER *args)
{
   CHECK(args->hAdapter - ADAPTER < 3 && model.adapters > 0);
   INJECT("CloseAdapter", true);
   --model.adapters;
   return 0;
}

static NTSTATUS APIENTRY
QueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *args)
{
   INJECT("QueryAdapterInfo", false);
   if (args->Type == KMTQAITYPE_ADAPTERTYPE) {
      D3DKMT_ADAPTERTYPE *type = args->pPrivateDriverData;
      type->RenderSupported = 1;
      type->SoftwareDevice = args->hAdapter == ADAPTER;
      return 0;
   }
   CHECK(args->Type == KMTQAITYPE_UMDRIVERPRIVATE && args->hAdapter != ADAPTER);
   if (args->hAdapter != ADAPTER + 2 ||
       args->PrivateDriverDataSize != sizeof(model.info))
      return REFUSED;
   memcpy(args->pPrivateDriverData, &model.info, sizeof(model.info));
   return 0;
}

static NTSTATUS APIENTRY
CreateDevice(D3DKMT_CREATEDEVICE *args)
{
   INJECT("CreateDevice", false);
   CHECK(args->hAdapter == ADAPTER + 2);
   args->hDevice = 0x200;
   ++model.devices;
   return 0;
}

static NTSTATUS APIENTRY
DestroyDevice(const D3DKMT_DESTROYDEVICE *args)
{
   CHECK(args->hDevice == 0x200 && model.devices > 0);
   INJECT("DestroyDevice", true);
   --model.devices;
   return 0;
}

static NTSTATUS APIENTRY
CreatePagingQueue(D3DKMT_CREATEPAGINGQUEUE *args)
{
   INJECT("CreatePagingQueue", false);
   args->hPagingQueue = 0x300;
   args->hSyncObject = 0x301;
   args->FenceValueCPUVirtualAddress = (void *)&model.done;
   ++model.queues;
   return 0;
}

static NTSTATUS APIENTRY
DestroyPagingQueue(D3DDDI_DESTROYPAGINGQUEUE *args)
{
   CHECK(args->hPagingQueue == 0x300 && model.queues > 0);
   INJECT("DestroyPagingQueue", true);
   --model.queues;
   return 0;
}

static NTSTATUS APIENTRY
WaitFromCpu(const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   INJECT("WaitForSynchronizationObjectFromCpu", false);
   if (args->ObjectHandleArray[0] == 0x302) {
      CHECK(args->ObjectCount == 1 && args->hAsyncEvent && args->FenceValueArray[0] &&
            model.fences == 1);
      if (model.finish_waits && (uint64_t)model.fence < args->FenceValueArray[0])
         model.fence = (LONG64)args->FenceValueArray[0];
      if ((uint64_t)model.fence >= args->FenceValueArray[0]) {
         CHECK(SetEvent(args->hAsyncEvent));
      } else {
         CHECK(model.wait_count < 64);
         model.waits[model.wait_count].value = args->FenceValueArray[0];
         CHECK(DuplicateHandle(GetCurrentProcess(), args->hAsyncEvent, GetCurrentProcess(),
                               &model.waits[model.wait_count].event, 0, FALSE,
                               DUPLICATE_SAME_ACCESS));
         ++model.wait_count;
      }
      return 0;
   }
   CHECK(args->ObjectCount == 1 && args->ObjectHandleArray[0] == 0x301 &&
         args->FenceValueArray[0] <= model.issued && !args->hAsyncEvent);
   if ((uint64_t)model.done < args->FenceValueArray[0])
      model.done = (LONG64)args->FenceValueArray[0];
   return 0;
}

static NTSTATUS APIENTRY
CreateAllocation2(D3DKMT_CREATEALLOCATION *args)
{
   INJECT("CreateAllocation2", false);
   CHECK(args->hDevice == 0x200 && args->NumAllocations == 1 && !*(const UINT *)&args->Flags &&
         !args->hResource && !args->pPrivateDriverData && !args->PrivateDriverDataSize &&
         !args->pAllocationInfo2->pSystemMem && !args->pAllocationInfo2->Flags.Value);
   /* AdmissionCreateAllocationImpl of the kernel driver, with its own checks. */
   ADMISSION_ALLOCATION_DESCRIPTION description;
   ADMISSION_ALLOCATION_OBJECT object;
   APPLE_AGX_U32 class_id = 0, flags = 0;
   unsigned long long aligned;
   if (AdmissionWin32AllocationCreateValidateEx(
          args->pAllocationInfo2->pPrivateDriverData,
          args->pAllocationInfo2->PrivateDriverDataSize, &description, &class_id, &flags,
          model.info.Classes[0].MaximumBytes) != AdmissionWin32TransportSuccess ||
       (class_id != 0u &&
        (description.Size & (ADMISSION_ALLOCATION_ALIGNMENT - 1u)) != 0ULL) ||
       !AdmissionAllocationAlign64K(description.Size, &aligned) ||
       !AdmissionAllocationCreate(&description, &object))
      return REFUSED;
   CHECK(class_id == AgxWin32BufferClassGeneral && flags == 0xf && description.CpuVisible);
   unsigned i = 1;
   while (model.allocs[i].used)
      ++i;
   model.allocs[i].used = true;
   model.allocs[i].size = aligned;
   model.allocs[i].data = calloc(1, aligned);
   args->pAllocationInfo2->hAllocation = 0x400 + i;
   return 0;
}

static unsigned
alloc_index(D3DKMT_HANDLE handle)
{
   CHECK(handle > 0x400 && handle < 0x480 && model.allocs[handle - 0x400].used);
   return handle - 0x400;
}

static NTSTATUS APIENTRY
DestroyAllocation2(const D3DKMT_DESTROYALLOCATION2 *args)
{
   unsigned i = alloc_index(args->phAllocationList[0]);
   CHECK(args->AllocationCount == 1 && !args->hResource && !model.allocs[i].locked);
   /* only a refused release of the ranges may leave it mapped */
   for (unsigned p = 0; p < model.page_count; ++p)
      CHECK(model.pages[p].alloc != i || destroy_failed);
   INJECT("DestroyAllocation2", true);
   free(model.allocs[i].data);
   memset(&model.allocs[i], 0, sizeof(model.allocs[i]));
   return 0;
}

static NTSTATUS APIENTRY
MakeResident(D3DDDI_MAKERESIDENT *args)
{
   unsigned i = alloc_index(args->AllocationList[0]);
   CHECK(args->hPagingQueue == 0x300 && args->NumAllocations == 1);
   INJECT("MakeResident", false);
   model.allocs[i].resident = true;
   args->PagingFenceValue = model.allocs[i].ready = ++model.issued;
   return PENDING;
}

static NTSTATUS APIENTRY
Lock2(D3DKMT_LOCK2 *args)
{
   unsigned i = alloc_index(args->hAllocation);
   CHECK(!model.allocs[i].locked && model.allocs[i].resident &&
         model.allocs[i].ready <= (uint64_t)model.done);
   INJECT("Lock2", false);
   model.allocs[i].locked = true;
   args->pData = model.allocs[i].data;
   return 0;
}

static NTSTATUS APIENTRY
Unlock2(const D3DKMT_UNLOCK2 *args)
{
   unsigned i = alloc_index(args->hAllocation);
   CHECK(model.allocs[i].locked);
   model.allocs[i].locked = false;
   INJECT("Unlock2", true);
   return 0;
}

static NTSTATUS APIENTRY
ReserveGpuVirtualAddress(D3DDDI_RESERVEGPUVIRTUALADDRESS *args)
{
   INJECT("ReserveGpuVirtualAddress", false);
   CHECK(args->hAdapter == ADAPTER + 2 && args->BaseAddress && args->Size &&
         !((args->BaseAddress | args->Size) & 0xffff) &&
         args->BaseAddress + args->Size <= 1ull << 39);
   int slot = -1;
   for (int i = 0; i < 8; ++i) {
      if (!model.ranges[i].size)
         slot = i;
      else if (args->BaseAddress < model.ranges[i].base + model.ranges[i].size &&
               model.ranges[i].base < args->BaseAddress + args->Size)
         return REFUSED;
   }
   CHECK(slot >= 0);
   model.ranges[slot].base = args->VirtualAddress = args->BaseAddress;
   model.ranges[slot].size = args->Size;
   return 0;
}

static void
remove_pages(uint64_t va, uint64_t size)
{
   for (unsigned p = 0; p < model.page_count;)
      if (model.pages[p].va - va < size)
         model.pages[p] = model.pages[--model.page_count];
      else
         ++p;
}

static NTSTATUS APIENTRY
FreeGpuVirtualAddress(const D3DKMT_FREEGPUVIRTUALADDRESS *args)
{
   INJECT("FreeGpuVirtualAddress", true);
   for (int i = 0; i < 8; ++i)
      if (model.ranges[i].size == args->Size && model.ranges[i].base == args->BaseAddress) {
         remove_pages(args->BaseAddress, args->Size);
         model.ranges[i].size = 0;
         return 0;
      }
   CHECK(!"free of a range that is not reserved");
   return REFUSED;
}

static NTSTATUS APIENTRY
MapGpuVirtualAddress(D3DDDI_MAPGPUVIRTUALADDRESS *args)
{
   const uint64_t va = args->BaseAddress, size = args->SizeInPages << 12;
   bool inside = false;
   for (int i = 0; i < 8; ++i)
      inside |= va >= model.ranges[i].base &&
                va + size <= model.ranges[i].base + model.ranges[i].size;
   CHECK(args->hPagingQueue == 0x300 && inside && size && !((va | size) % PAGE));
   INJECT("MapGpuVirtualAddress", false);

   remove_pages(va, size);
   if (args->Protection.NoAccess) {
      CHECK(!args->hAllocation && !args->Protection.Write);
   } else {
      unsigned i = alloc_index(args->hAllocation);
      const uint64_t offset = args->OffsetInPages << 12;
      CHECK(!(offset % PAGE) && offset + size <= model.allocs[i].size &&
            model.allocs[i].resident && model.allocs[i].ready <= (uint64_t)model.done);
      for (uint64_t o = 0; o < size; o += PAGE) {
         CHECK(model.page_count < 4096);
         model.pages[model.page_count].va = va + o;
         model.pages[model.page_count].offset = offset + o;
         model.pages[model.page_count].alloc = i;
         model.pages[model.page_count].write = args->Protection.Write;
         model.pages[model.page_count++].execute = args->Protection.Execute;
      }
   }
   args->VirtualAddress = va;
   args->PagingFenceValue = ++model.issued;
   return PENDING;
}

static NTSTATUS APIENTRY
CreateSynchronizationObject2(D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *args)
{
   INJECT("CreateSynchronizationObject2", false);
   CHECK(args->hDevice == 0x200 && args->Info.Type == D3DDDI_MONITORED_FENCE &&
         !args->Info.Flags.Value && args->Info.MonitoredFence.EngineAffinity == 1 &&
         !args->Info.MonitoredFence.InitialFenceValue && !model.fences);
   unsigned ranges = 0;
   for (int i = 0; i < 8; ++i)
      ranges += model.ranges[i].size != 0;
   CHECK(ranges == AGX_WIN32_VA_COUNT); /* the ranges come first */
   ++model.fences;
   model.fence = 0;
   args->hSyncObject = 0x302;
   args->Info.MonitoredFence.FenceValueCPUVirtualAddress = (void *)&model.fence;
   return 0;
}

static NTSTATUS APIENTRY
DestroySynchronizationObject(const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *args)
{
   CHECK(args->hSyncObject == 0x302 && model.fences == 1 && model.devices);
   INJECT("DestroySynchronizationObject", true);
   --model.fences;
   return 0;
}

static void
model_reach(uint64_t value)
{
   model.fence = (LONG64)value;
   for (unsigned i = 0; i < model.wait_count;) {
      if (model.waits[i].value > value) {
         ++i;
         continue;
      }
      SetEvent(model.waits[i].event);
      CloseHandle(model.waits[i].event);
      model.waits[i] = model.waits[--model.wait_count];
   }
}

static NTSTATUS APIENTRY
SignalFromCpu(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   INJECT("SignalSynchronizationObjectFromCpu", false);
   CHECK(args->hDevice == 0x200 && args->ObjectCount == 1 &&
         args->ObjectHandleArray[0] == 0x302 && !args->Flags.Value &&
         args->FenceValueArray[0] > (uint64_t)model.fence);
   model_reach(args->FenceValueArray[0]);
   return 0;
}

static NTSTATUS APIENTRY
GetDeviceState(D3DKMT_GETDEVICESTATE *args)
{
   INJECT("GetDeviceState", false);
   CHECK(args->hDevice == 0x200);
   if (args->StateType == D3DKMT_DEVICESTATE_EXECUTION)
      args->ExecutionState = model.state;
   else
      memset(&args->PageFaultState, 0, sizeof(args->PageFaultState));
   return 0;
}

static const struct agx_wddm_thunks thunks = {
   EnumAdapters2, CloseAdapter, QueryAdapterInfo, CreateDevice, DestroyDevice,
   CreatePagingQueue, DestroyPagingQueue, WaitFromCpu, CreateAllocation2,
   DestroyAllocation2, MakeResident, Lock2, Unlock2, ReserveGpuVirtualAddress,
   MapGpuVirtualAddress, FreeGpuVirtualAddress, CreateSynchronizationObject2,
   DestroySynchronizationObject, SignalFromCpu, GetDeviceState};

/* The series */
#define WINDOW 48u /* pages in each half: shader window, user heap */
static struct { uint32_t bo; uint64_t offset; bool write; } want[2 * WINDOW];
static uint32_t state;

static uint32_t
random_below(uint32_t limit)
{
   state = state * 1664525u + 1013904223u;
   return (uint32_t)(((uint64_t)(state >> 8) * limit) >> 24);
}

static uint64_t
window_va(unsigned page)
{
   return page < WINDOW ? AGX_WIN32_USC_BASE + AGX_WIN32_USC_FIRST + (uint64_t)page * PAGE
                        : (128ull << 30) + (uint64_t)(page - WINDOW) * PAGE;
}

/* The page table is what DRM would have, or empty before the first queue.
 * alloc_of turns a handle into the allocation of the model through the data. */
static void
compare(bool attached, void *const *data)
{
   unsigned expected = 0;
   for (unsigned page = 0; page < 2 * WINDOW; ++page) {
      if (!want[page].bo || !attached)
         continue;
      ++expected;
      unsigned p = 0;
      while (p < model.page_count && model.pages[p].va != window_va(page))
         ++p;
      CHECK(p < model.page_count);
      CHECK(model.pages[p].offset == want[page].offset &&
            model.pages[p].write == want[page].write &&
            model.pages[p].execute == (page < WINDOW));
      CHECK(model.allocs[model.pages[p].alloc].data == data[want[page].bo]);
   }
   CHECK(model.page_count == expected);
}

static void
begin(unsigned new_seed, unsigned new_fail_at, NTSTATUS status)
{
   seed = state = new_seed;
   calls = 0;
   fail_at = new_fail_at;
   fail_status = status;
   failed = "";
   destroy_failed = false;
   memset(want, 0, sizeof(want));
   memset(&model, 0, sizeof(model));
   model.state = D3DKMT_DEVICEEXECUTION_ACTIVE;
   model.info = (AGX_WIN32_DEVICE_INFO){
      .Magic = AGX_WIN32_DEVICE_INFO_MAGIC, .Version = AGX_WIN32_DEVICE_INFO_VERSION,
      .Bytes = sizeof(model.info), .BootGeneration = 1, .GpuGeneration = 13,
      .GpuVariant = AgxWin32GpuG13G, .PageBytes = PAGE, .ClassCount = 3,
      .Classes[0] = {AgxWin32BufferClassGeneral, PAGE, 1u << 30, 0xf},
      .CoresPerCluster = 8, .CoreMask = 0xfe, .Features = 1};
}

/* Everything is closed. */
static void
end(void)
{
   if (!destroy_failed) {
      CHECK(!model.adapters && !model.devices && !model.queues && !model.page_count &&
            !model.fences);
      for (int i = 0; i < 8; ++i)
         CHECK(!model.ranges[i].size);
      for (int i = 0; i < 128; ++i)
         CHECK(!model.allocs[i].used);
   } else {
      for (int i = 0; i < 128; ++i)
         free(model.allocs[i].data);
   }
   for (unsigned i = 0; i < model.wait_count; ++i)
      CloseHandle(model.waits[i].event);
   model.wait_count = 0;
}

/* The calls made. */
static unsigned
run(unsigned new_seed, unsigned new_fail_at, NTSTATUS status)
{
   struct { uint32_t handle, pages; } bos[8] = {0};
   void *data[64] = {0};
   bool attached = false, lost = false;

   begin(new_seed, new_fail_at, status);
   int fd = agx_win32_open();
   if (fd < 0)
      goto closed;
   struct drm_asahi_params_global params;
   struct drm_asahi_get_params get = {.pointer = (uintptr_t)&params, .size = sizeof(params)};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GET_PARAMS, &get));
   CHECK(params.core_masks[0] == 0xfe && params.num_cores_per_cluster == 8 &&
         params.features == DRM_ASAHI_FEATURE_SOFT_FAULTS);
   struct drm_asahi_vm_create vm = {0};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_CREATE, &vm));

   for (unsigned step = 0; step < 150 && !lost; ++step) {
      const unsigned slot = random_below(8), kind = random_below(10);
      int result = 0;

      if (step == 40 || (step > 40 && !attached)) {
         struct drm_asahi_queue_create queue = {
            .vm_id = 1, .usc_exec_base = AGX_WIN32_USC_BASE};
         result = agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_QUEUE_CREATE, &queue);
         attached = !result;
      } else if (!bos[slot].handle) {
         const uint32_t pages = 1 + random_below(12);
         struct drm_asahi_gem_create create = {.size = (uint64_t)pages * PAGE};
         result = agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_CREATE, &create);
         if (!result) {
            CHECK(create.handle < 64);
            bos[slot].handle = create.handle;
            bos[slot].pages = pages;
            void *map = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                             fd, (uint64_t)create.handle * PAGE);
            if (map == MAP_FAILED) {
               CHECK(fail_at);
               map = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED,
                          fd, (uint64_t)create.handle * PAGE);
               CHECK(map != MAP_FAILED); /* one refusal, then it works */
            }
            data[create.handle] = map;
         }
      } else if (kind == 0) {
         struct drm_gem_close close = {.handle = bos[slot].handle};
         result = agx_win32_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close);
         if (!result) {
            for (unsigned p = 0; p < 2 * WINDOW; ++p)
               if (want[p].bo == bos[slot].handle)
                  want[p].bo = 0;
            bos[slot].handle = 0;
         }
      } else {
         const bool unbind = kind < 3, single = kind == 3, write = random_below(2);
         const unsigned half = random_below(2) * WINDOW;
         unsigned count = 1 + random_below(unbind || single ? 20 : bos[slot].pages);
         const unsigned first = random_below(WINDOW - count + 1);
         const unsigned offset =
            random_below(single ? bos[slot].pages : unbind ? 1 : bos[slot].pages - count + 1);
         struct drm_asahi_gem_bind_op op = {
            .flags = unbind ? DRM_ASAHI_BIND_UNBIND
                            : DRM_ASAHI_BIND_READ | (write ? DRM_ASAHI_BIND_WRITE : 0) |
                                 (single ? DRM_ASAHI_BIND_SINGLE_PAGE : 0),
            .handle = unbind ? 0 : bos[slot].handle,
            .offset = (uint64_t)offset * PAGE,
            .range = (uint64_t)count * PAGE,
            .addr = window_va(half + first)};
         struct drm_asahi_vm_bind bind = {
            .vm_id = 1, .num_binds = 1, .stride = sizeof(op), .userptr = (uintptr_t)&op};
         result = agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_BIND, &bind);
         for (unsigned p = 0; p < count && !result; ++p) {
            want[half + first + p].bo = op.handle;
            want[half + first + p].offset = op.offset + (single ? 0 : (uint64_t)p * PAGE);
            want[half + first + p].write = write;
         }
      }

      if (result) {
         CHECK(fail_at && calls >= fail_at);
         /* Lost, or as before the call? */
         struct drm_asahi_get_time time = {0};
         lost = agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GET_TIME, &time) != 0;
      }
      if (!lost)
         compare(attached, data);
   }
   struct drm_asahi_submit submit = {0};
   CHECK(agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_SUBMIT, &submit) == -1);
   agx_win32_close(fd);
   agx_win32_close(fd);

closed:
   end();
   return calls;
}

/* Sync objects. The reference keeps every node of every object. */
#define SYNCS 6u
struct node { uint64_t point, gpu; };
static struct reference {
   uint32_t handle;
   bool timeline;
   unsigned count;
   struct node nodes[512];
} refs[SYNCS];

/* 0 unsubmitted, 1 submitted, 2 reached; *gpu: what must finish first */
static int
reference_state(const struct reference *ref, uint64_t point, uint64_t *gpu)
{
   unsigned last = 0;
   *gpu = 0;
   while (last < ref->count && ref->nodes[last].point < point)
      ++last;
   if (last == ref->count)
      return 0;
   for (unsigned i = 0; i <= last; ++i)
      if (ref->nodes[i].gpu > *gpu)
         *gpu = ref->nodes[i].gpu;
   return *gpu <= (uint64_t)model.fence ? 2 : 1;
}

static void
reference_add(struct reference *ref, uint64_t point, uint64_t gpu)
{
   if (!ref->timeline)
      ref->count = 0; /* a new fence replaces the old one */
   CHECK(ref->count < 512);
   ref->nodes[ref->count++] = (struct node){ref->timeline ? point : 1, gpu};
}

static uint64_t
reference_last(const struct reference *ref)
{
   return ref->count ? ref->nodes[ref->count - 1].point : 0;
}

static int
open_queue(void)
{
   int fd = agx_win32_open();
   struct drm_asahi_vm_create vm = {0};
   struct drm_asahi_queue_create queue = {
      .vm_id = 1, .usc_exec_base = AGX_WIN32_USC_BASE};
   if (fd < 0)
      return -1;
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_CREATE, &vm));
   if (agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_QUEUE_CREATE, &queue)) {
      CHECK(fail_at);
      agx_win32_close(fd);
      return -1;
   }
   return fd;
}

static unsigned
sync_run(unsigned new_seed, unsigned new_fail_at)
{
   uint64_t issued = 0; /* submissions */

   begin(new_seed, new_fail_at, REFUSED);
   memset(refs, 0, sizeof(refs));
   int fd = open_queue();
   if (fd < 0)
      goto closed;
   struct util_sync_provider *p = agx_win32_sync_provider(fd);
   CHECK(p);

   for (unsigned step = 0; step < 400; ++step) {
      struct reference *ref = &refs[random_below(SYNCS)];
      const unsigned kind = random_below(12);
      const uint64_t next = ref->timeline ? reference_last(ref) + 1 + random_below(3) : 0;
      uint64_t gpu, point = next;
      int result = 0;

      if (!ref->handle) {
         const bool signaled = random_below(4) == 0;
         result = p->create(p, signaled ? DRM_SYNCOBJ_CREATE_SIGNALED : 0, &ref->handle);
         if (!result) {
            ref->timeline = random_below(2);
            ref->count = 0;
            if (signaled)
               reference_add(ref, 1, 0);
         }
      } else if (kind == 0) {
         CHECK(!p->destroy(p, ref->handle));
         CHECK(p->destroy(p, ref->handle) == -1 && errno == EINVAL);
         ref->handle = 0;
      } else if (kind == 1) {
         result = ref->timeline ? p->timeline_signal(p, &ref->handle, &point, 1)
                                : p->signal(p, &ref->handle, 1);
         if (!result)
            reference_add(ref, point, 0);
      } else if (kind == 2 && !ref->timeline) {
         CHECK(!p->reset(p, &ref->handle, 1));
         ref->count = 0;
      } else if (kind <= 4) {
         /* what a submission does with its signal operations */
         result = agx_win32_syncs_attach(agx_win32_syncs_get(fd), ref->handle, point,
                                         issued + 1);
         if (!result)
            reference_add(ref, point, ++issued);
      } else if (kind <= 6) {
         struct reference *from = &refs[random_below(SYNCS)];
         const uint64_t source = from->timeline ? random_below(13) : 0; /* 0: the last */
         if (!from->handle || from == ref)
            continue;
         const int known = reference_state(from, source ? source : reference_last(from), &gpu);
         CHECK((agx_win32_syncs_submitted(agx_win32_syncs_get(fd), from->handle, source) == 0) ==
                  (known != 0) || agx_win32_lost(fd));
         result = p->transfer(p, ref->handle, point, from->handle, source, 0);
         if (!known) {
            CHECK(result == -1);
            result = agx_win32_lost(fd) ? -1 : 0;
         } else if (!result) {
            reference_add(ref, point, gpu);
         }
      } else if (kind == 7) {
         if ((uint64_t)model.fence < issued)
            result = agx_win32_fence_signal(
               fd, model.fence + 1 + random_below((uint32_t)(issued - model.fence)));
      } else if (kind == 8) {
         uint64_t value, expected = 0;
         result = p->query(p, &ref->handle, &value, 1, 0);
         for (unsigned i = 0; i < ref->count; ++i)
            if (reference_state(ref, ref->nodes[i].point, &gpu) == 2)
               expected = ref->nodes[i].point;
         CHECK(result || value == expected);
      } else {
         uint32_t handles[SYNCS], first = ~0u, expected_first = ~0u;
         uint64_t points[SYNCS];
         unsigned count = 0, ready = 0, hopeless = 0;
         const bool all = random_below(2), available = random_below(3) == 0;
         const bool block = random_below(3) == 0, timeline = ref->timeline;
         for (unsigned i = 0; i < SYNCS; ++i) {
            if (!refs[i].handle || refs[i].timeline != timeline || random_below(2))
               continue;
            points[count] = timeline ? 1 + random_below(12) : 0;
            handles[count] = refs[i].handle;
            const int known = reference_state(&refs[i], timeline ? points[count] : 1, &gpu);
            hopeless += !known;
            if (known == 2 || (known == 1 && available)) {
               if (!ready++)
                  expected_first = count;
            }
            ++count;
         }
         if (!count)
            continue;
         const unsigned flags = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT |
                                (all ? DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL : 0) |
                                (available ? DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE : 0);
         bool done = all ? ready == count : ready;
         /* A blocking wait for the GPU, which then finishes at once. */
         const bool finish = block && !done && !available && (all ? !hopeless : hopeless < count);
         model.finish_waits = finish;
         result = timeline
                     ? p->timeline_wait(p, handles, points, count,
                                        finish ? INT64_MAX : 0, flags, &first)
                     : p->wait(p, handles, count, finish ? INT64_MAX : 0, flags, &first);
         model.finish_waits = false;
         if (finish) {
            CHECK(!result || agx_win32_lost(fd));
         } else if (!agx_win32_lost(fd)) {
            CHECK(done ? !result && first == expected_first : result == -1 && errno == ETIME);
            result = 0;
         }
      }

      if (agx_win32_lost(fd)) {
         CHECK(fail_at && calls >= fail_at);
         uint64_t zero = 0;
         CHECK(p->timeline_wait(p, NULL, &zero, 0, INT64_MAX, 0, NULL) == -1 && errno == EIO);
         struct drm_asahi_get_time time = {0};
         CHECK(agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GET_TIME, &time) == -1 && errno == EIO);
         break;
      }
      /* The only other failure is a CPU signal of the fence that the test made. */
      CHECK(!result || (fail_at && calls >= fail_at));
   }
   p->finalize(p);
   agx_win32_close(fd);
closed:
   end();
   return calls;
}

/* Waits that really block, ended from another thread. */
static struct {
   int fd, kind;
   uint32_t handle;
} other;

static DWORD WINAPI
other_thread(void *unused)
{
   uint64_t point = 3;
   (void)unused;
   Sleep(30);
   switch (other.kind) {
   case 0: /* wait before signal, from the CPU */
      CHECK(!agx_win32_syncobj_timeline_signal(other.fd, &other.handle, &point, 1));
      break;
   case 1: /* wait before submit, then the GPU */
      CHECK(!agx_win32_syncs_attach(agx_win32_syncs_get(other.fd), other.handle, 3, 1));
      Sleep(30);
      CHECK(!agx_win32_fence_signal(other.fd, 1));
      break;
   case 2: /* the GPU was reset */
      model_reach(UINT64_MAX);
      break;
   case 3: /* the device stopped and nobody signals */
      model.state = D3DKMT_DEVICEEXECUTION_ERROR_DMAPAGEFAULT;
      break;
   case 4:
      agx_win32_syncs_stop(agx_win32_syncs_get(other.fd));
      break;
   }
   return 0;
}

static void
blocking_waits(void)
{
   for (other.kind = 0; other.kind < 5; ++other.kind) {
      begin(100 + other.kind, 0, 0);
      uint64_t point = 3;
      other.fd = open_queue();
      CHECK(other.fd >= 0 && !agx_win32_syncobj_create(other.fd, 0, &other.handle));
      if (other.kind == 2 || other.kind == 3)
         CHECK(!agx_win32_syncs_attach(agx_win32_syncs_get(other.fd), other.handle, 3, 1));
      HANDLE thread = CreateThread(NULL, 0, other_thread, NULL, 0, NULL);
      CHECK(thread);
      const int64_t start = os_time_get_nano();
      int result = agx_win32_syncobj_timeline_wait(
         other.fd, &other.handle, &point, 1, start + 20000000000ll,
         DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, NULL);
      const int error = errno;
      const int64_t ms = (os_time_get_nano() - start) / 1000000;
      CHECK(other.kind < 2 ? !result : result == -1 && error == EIO);
      CHECK(ms >= 20 && ms < 5000 && agx_win32_lost(other.fd) == (other.kind >= 2));
      WaitForSingleObject(thread, INFINITE);
      CloseHandle(thread);
      agx_win32_close(other.fd);
      end();
   }
   /* and one that times out */
   begin(200, 0, 0);
   uint32_t handle;
   int fd = open_queue();
   CHECK(!agx_win32_syncobj_create(fd, 0, &handle));
   CHECK(!agx_win32_syncs_attach(agx_win32_syncs_get(fd), handle, 0, 1));
   const int64_t start = os_time_get_nano();
   CHECK(agx_win32_syncobj_timeline_wait(fd, &handle, NULL, 1, start + 50000000, 0, NULL) == -1 &&
         errno == ETIME);
   CHECK(os_time_get_nano() - start >= 50000000 && !agx_win32_lost(fd));
   agx_win32_close(fd);
   end();
}

/* Two owners of the address space, and descriptions of a wrong device. */
static void
refusals(void)
{
   run(1, 0, 0);
   int a = agx_win32_open(), b = agx_win32_open();
   struct drm_asahi_vm_create vm = {0};
   struct drm_asahi_queue_create queue = {
      .vm_id = 1, .usc_exec_base = AGX_WIN32_USC_BASE};
   CHECK(a >= 0 && b >= 0 && a != b);
   CHECK(!agx_win32_ioctl(a, DRM_IOCTL_ASAHI_VM_CREATE, &vm));
   CHECK(!agx_win32_ioctl(b, DRM_IOCTL_ASAHI_VM_CREATE, &vm));
   CHECK(!agx_win32_ioctl(a, DRM_IOCTL_ASAHI_QUEUE_CREATE, &queue));
   CHECK(agx_win32_ioctl(b, DRM_IOCTL_ASAHI_QUEUE_CREATE, &queue) == -1 && errno == EBUSY);
   agx_win32_close(a);
   CHECK(!agx_win32_ioctl(b, DRM_IOCTL_ASAHI_QUEUE_CREATE, &queue));
   agx_win32_close(b);

   const AGX_WIN32_DEVICE_INFO good = model.info;
   for (int i = 0; i < 6; ++i) {
      model.info = good;
      switch (i) {
      case 0: model.info.Version = 2; break;
      case 1: model.info.GpuGeneration = 14; break;
      case 2: model.info.PageBytes = 0x1000; break;
      case 3: model.info.Features = 0x80; break;
      case 4: model.info.CoreMask = 0; break;
      case 5: model.info.Classes[0].Flags = 0x4; break;
      }
      CHECK(agx_win32_open() == -1 && !model.adapters && !model.devices);
   }
   model.info = good;
   SetEnvironmentVariableA("AGX_VK_DEVICE", NULL);
   CHECK(agx_win32_open() == -1);
   SetEnvironmentVariableA("AGX_VK_DEVICE", "wddm");
}

int
main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   SetEnvironmentVariableA("AGX_VK_DEVICE", "wddm");
   agx_wddm_set_thunks(&thunks);

   refusals();
   printf("refusals: ok\n");
   unsigned total = 0;
   for (unsigned s = 1; s <= 300; ++s)
      total += run(s, 0, 0);
   printf("300 series, %u calls: page tables equal\n", total);
   total = 0;
   for (unsigned s = 1; s <= 2000; ++s)
      total += sync_run(s, 0);
   printf("2000 series of sync objects, %u calls: equal\n", total);
   blocking_waits();
   printf("blocking waits: ok\n");

   freopen("NUL", "w", stderr); /* the refusals below are intended */
   unsigned failures = 0;
   for (unsigned s = 1; s <= 6; ++s) {
      const unsigned count = run(s, 0, 0);
      for (unsigned n = 1; n <= count; ++n, failures += 2) {
         run(s, n, REFUSED);
         run(s, n, NO_MEMORY_);
      }
   }
   for (unsigned s = 1; s <= 40; ++s) {
      const unsigned count = sync_run(s, 0);
      for (unsigned n = 1; n <= count; ++n, ++failures)
         sync_run(s, n);
   }
   printf("%u single failures: no leak, no wrong state\n", failures);
   printf("PASS\n");
   return 0;
}
