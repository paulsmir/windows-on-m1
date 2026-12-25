/* BOs and GPU mappings of the AppleAgx adapter through the D3DKMT thunks.
 *
 * WINDOWS CONTRACT (d3dkmthk.h, WDDM 2 GPU virtual addressing): an allocation
 * needs MakeResident before the GPU or a lock uses it; MakeResident and
 * MapGpuVirtualAddress finish at a fence value of the paging queue; a range
 * reserved with ReserveGpuVirtualAddress can be mapped, mapped over, and put
 * back with Protection.NoAccess; the address space belongs to the process.
 * AGX CONTRACT (render-admission): 16 KiB pages, 39 address bits, allocations
 * described by ADMISSION_WIN32_ALLOCATION_CREATE.
 *
 * Submission needs the switch AGX_VK_SUBMIT. Without it no context is made and
 * no thunk that submits is loaded. With "compute" a job goes to Windows only
 * after the KMD has answered two read-only questions: that every mapping is in
 * the page tables the GPU walks, and that it would accept the envelope. With
 * "render" also renders go; for each the KMD first lends memory of its own. */
#include "agx_win32_backend.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agx_win32_backend_wddm.h"

#include "apple_agx_g3_copy_abi.h"
#include "apple_agx_g3_copy_query_receipt.h"
#include "apple_agx_g3_private_abi.h"
#include "apple_agx_g4_preflight.h"
#include "render_win32_transport.h"

#define STATUS_PENDING_       ((NTSTATUS)0x00000103L)
#define STATUS_NO_MEMORY_     ((NTSTATUS)0xc0000017L)
#define STATUS_RESOURCES_     ((NTSTATUS)0xc000009aL)
#define STATUS_NO_VIDEO_      ((NTSTATUS)0xc01e0100L)
#define STATUS_BUSY_          ((NTSTATUS)0x80000011L)
#define STATUS_HARDWARE_      ((NTSTATUS)0xc0000483L)

struct agx_win32_device {
   D3DKMT_HANDLE adapter, device, paging_queue, paging_sync;
   const volatile LONG64 *paging_fence;
   D3DKMT_HANDLE sync; /* the monitored fence, from the first queue */
   const volatile LONG64 *fence;
   D3DKMT_HANDLE context; /* only with the submit switch */
   uint64_t value;        /* the signal of the last job */
   bool unsignalled;      /* Windows may have a job without its signal */
   enum agx_win32_submit_mode mode;
   unsigned reserved; /* how many of agx_win32_va_ranges are ours */
};

struct agx_win32_alloc {
   D3DKMT_HANDLE handle;
   uint64_t size;
   bool locked;
};

static struct agx_wddm_thunks kmt;
static struct agx_wddm_submit_thunks kmt_submit;
static INIT_ONCE kmt_once = INIT_ONCE_STATIC_INIT;
static INIT_ONCE kmt_submit_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK
load_thunks(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
   (void)once, (void)parameter, (void)context;
   HMODULE gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
   if (!gdi)
      return FALSE;
#define LOAD(name, type)                                                       \
   if (!(*(FARPROC *)&kmt.name = GetProcAddress(gdi, "D3DKMT" #name)))         \
      return FALSE;
   AGX_WDDM_THUNKS(LOAD)
#undef LOAD
   return TRUE;
}

static BOOL CALLBACK
load_submit_thunks(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
   (void)once, (void)parameter, (void)context;
   HMODULE gdi = LoadLibraryExW(L"gdi32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
   if (!gdi)
      return FALSE;
#define LOAD(name, type)                                                       \
   if (!(*(FARPROC *)&kmt_submit.name = GetProcAddress(gdi, "D3DKMT" #name)))  \
      return FALSE;
   AGX_WDDM_SUBMIT_THUNKS(LOAD)
#undef LOAD
   return TRUE;
}

void
agx_wddm_set_thunks(const struct agx_wddm_thunks *thunks,
                    const struct agx_wddm_submit_thunks *submit)
{
   BOOL pending;
   InitOnceBeginInitialize(&kmt_once, 0, &pending, NULL);
   if (pending)
      InitOnceComplete(&kmt_once, 0, NULL);
   InitOnceBeginInitialize(&kmt_submit_once, 0, &pending, NULL);
   if (pending)
      InitOnceComplete(&kmt_submit_once, 0, NULL);
   kmt = *thunks;
   kmt_submit = *submit;
}

static int
fail(const char *what, NTSTATUS status, int error)
{
   fprintf(stderr, "agx_wddm: %s: status 0x%08lx\n", what, (unsigned long)status);
   return error;
}

/* The errno of a call that was refused and so changed nothing. */
static int
refused(const char *what, NTSTATUS status)
{
   const bool memory = status == STATUS_NO_MEMORY_ ||
                       status == STATUS_RESOURCES_ || status == STATUS_NO_VIDEO_;
   return fail(what, status, memory ? ENOMEM : ENODEV);
}

/* The call that returned `status` and `value` was accepted. Its memory and
 * page tables may be used only after the fence, so any doubt is EIO. */
static int
wait_paging(struct agx_win32_device *device, NTSTATUS status, UINT64 value)
{
   if (!value)
      return status == STATUS_PENDING_ ? fail("paging without a fence", status, EIO) : 0;

   const UINT64 done = (UINT64)ReadAcquire64(device->paging_fence);
   if (done != UINT64_MAX && done >= value)
      return 0;

   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
      .hDevice = device->device,
      .ObjectCount = 1,
      .ObjectHandleArray = &device->paging_sync,
      .FenceValueArray = &value,
   };
   status = kmt.WaitForSynchronizationObjectFromCpu(&wait);
   return status < 0 ? fail("wait for the paging fence", status, EIO) : 0;
}

static bool
info_valid(const AGX_WIN32_DEVICE_INFO *info)
{
   const AGX_WIN32_BUFFER_CLASS_INFO *general = &info->Classes[0];
   const uint32_t cpu_gpu = AppleAgxWin32BufferCpuRead | AppleAgxWin32BufferCpuWrite |
                            AppleAgxWin32BufferGpuRead | AppleAgxWin32BufferGpuWrite;
   return info->Magic == AGX_WIN32_DEVICE_INFO_MAGIC &&
          info->Version == AGX_WIN32_DEVICE_INFO_VERSION &&
          info->Bytes == sizeof(*info) && info->GpuGeneration == 13 &&
          info->GpuVariant == AgxWin32GpuG13G &&
          info->PageBytes == AGX_WIN32_PAGE &&
          !(info->Features & ~AGX_WIN32_DEVICE_FEATURES_KNOWN) &&
          general->ClassId == AgxWin32BufferClassGeneral &&
          general->MinimumAlignment == AGX_WIN32_PAGE &&
          (general->Flags & cpu_gpu) == cpu_gpu && general->MaximumBytes;
}

static bool
query_info(D3DKMT_HANDLE adapter, AGX_WIN32_DEVICE_INFO *info)
{
   D3DKMT_ADAPTERTYPE type = {0};
   D3DKMT_QUERYADAPTERINFO query = {
      .hAdapter = adapter,
      .Type = KMTQAITYPE_ADAPTERTYPE,
      .pPrivateDriverData = &type,
      .PrivateDriverDataSize = sizeof(type),
   };
   if (kmt.QueryAdapterInfo(&query) < 0 || !type.RenderSupported ||
       type.SoftwareDevice)
      return false;

   memset(info, 0, sizeof(*info));
   query.Type = KMTQAITYPE_UMDRIVERPRIVATE;
   query.pPrivateDriverData = info;
   query.PrivateDriverDataSize = sizeof(*info);
   return kmt.QueryAdapterInfo(&query) >= 0 && info_valid(info);
}

static void
close_adapter(D3DKMT_HANDLE adapter)
{
   D3DKMT_CLOSEADAPTER close = {adapter};
   (void)kmt.CloseAdapter(&close);
}

/* The enumeration opens every adapter; all but ours are closed again. */
static D3DKMT_HANDLE
find_adapter(AGX_WIN32_DEVICE_INFO *info)
{
   D3DKMT_ADAPTERINFO adapters[MAX_ENUM_ADAPTERS] = {0};
   D3DKMT_ENUMADAPTERS2 list = {MAX_ENUM_ADAPTERS, adapters};
   D3DKMT_HANDLE found = 0;

   NTSTATUS status = kmt.EnumAdapters2(&list);
   if (status < 0) {
      fail("EnumAdapters2", status, 0);
      return 0;
   }
   for (ULONG i = 0; i < list.NumAdapters; ++i) {
      AGX_WIN32_DEVICE_INFO candidate;
      if (!found && query_info(adapters[i].hAdapter, &candidate)) {
         found = adapters[i].hAdapter;
         *info = candidate;
      } else {
         close_adapter(adapters[i].hAdapter);
      }
   }
   return found;
}

static int
wddm_release(struct agx_win32_device *device)
{
   int error = 0;

   while (device->reserved) {
      const struct agx_win32_va_range *range = &agx_win32_va_ranges[--device->reserved];
      D3DKMT_FREEGPUVIRTUALADDRESS request = {
         .hAdapter = device->adapter,
         .BaseAddress = range->base,
         .Size = range->size,
      };
      NTSTATUS status = kmt.FreeGpuVirtualAddress(&request);
      if (status < 0)
         error = fail("FreeGpuVirtualAddress", status, EIO);
   }
   return error;
}

static void
destroy_queue(struct agx_win32_device *device)
{
   if (device->context) {
      D3DKMT_DESTROYCONTEXT destroy = {device->context};
      (void)kmt_submit.DestroyContext(&destroy);
   }
   device->context = 0;
   if (device->sync) {
      D3DKMT_DESTROYSYNCHRONIZATIONOBJECT destroy = {device->sync};
      (void)kmt.DestroySynchronizationObject(&destroy);
   }
   device->sync = 0;
   device->fence = NULL;
}

static int
create_context(struct agx_win32_device *device)
{
   ADMISSION_WIN32_CONTEXT_CREATE description = {
      .Magic = ADMISSION_WIN32_CONTEXT_MAGIC,
      .Version = ADMISSION_WIN32_CONTEXT_VERSION,
      .Bytes = sizeof(description),
      .Generation = 1, /* the same for every context of a device */
   };
   D3DKMT_CREATECONTEXTVIRTUAL create = {
      .hDevice = device->device,
      .EngineAffinity = 1,
      .pPrivateDriverData = &description,
      .PrivateDriverDataSize = sizeof(description),
      .ClientHint = D3DKMT_CLIENTHINT_VULKAN,
   };
   NTSTATUS status = kmt_submit.CreateContextVirtual(&create);
   if (status >= 0 && create.hContext) {
      device->context = create.hContext;
      return 0;
   }
   destroy_queue(device);
   return status < 0 ? refused("CreateContextVirtual", status)
                     : fail("CreateContextVirtual without a handle", status, ENODEV);
}

/* After the reservation, so that the address Windows gives the fence cannot
 * lie in our ranges. */
static int
wddm_queue_open(struct agx_win32_device *device)
{
   D3DKMT_CREATESYNCHRONIZATIONOBJECT2 create = {
      .hDevice = device->device,
      .Info.Type = D3DDDI_MONITORED_FENCE,
      .Info.MonitoredFence.EngineAffinity = 1,
   };
   NTSTATUS status = kmt.CreateSynchronizationObject2(&create);
   if (status < 0)
      return refused("CreateSynchronizationObject2", status);
   device->sync = create.hSyncObject;
   device->fence = create.Info.MonitoredFence.FenceValueCPUVirtualAddress;
   if (!device->sync || !device->fence) {
      destroy_queue(device);
      return fail("no fence address", status, ENODEV);
   }
   return device->mode != AGX_WIN32_SUBMIT_NONE ? create_context(device) : 0;
}

/* Windows sets the fences of a device it has reset to the largest value. */
static int
wddm_fence_done(struct agx_win32_device *device, uint64_t *value)
{
   *value = device->fence ? (uint64_t)ReadAcquire64(device->fence) : 0;
   return *value == UINT64_MAX ? fail("the GPU was reset", 0, EIO) : 0;
}

static int
wddm_fence_wait(struct agx_win32_device *device, uint64_t value, void *event)
{
   const UINT64 target = value;
   D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait = {
      .hDevice = device->device,
      .ObjectCount = 1,
      .ObjectHandleArray = &device->sync,
      .FenceValueArray = &target,
      .hAsyncEvent = event,
   };
   NTSTATUS status = device->sync ? kmt.WaitForSynchronizationObjectFromCpu(&wait) : -1;
   return status < 0 ? fail("wait for the fence", status, EIO) : 0;
}

static int
wddm_fence_signal(struct agx_win32_device *device, uint64_t value)
{
   const UINT64 target = value;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU signal = {
      .hDevice = device->device,
      .ObjectCount = 1,
      .ObjectHandleArray = &device->sync,
      .FenceValueArray = &target,
   };
   NTSTATUS status = device->sync ? kmt.SignalSynchronizationObjectFromCpu(&signal) : -1;
   return status < 0 ? fail("signal of the fence", status, EIO) : 0;
}

static int
wddm_check(struct agx_win32_device *device)
{
   D3DKMT_GETDEVICESTATE get = {
      .hDevice = device->device, .StateType = D3DKMT_DEVICESTATE_EXECUTION};
   NTSTATUS status = kmt.GetDeviceState(&get);
   if (status < 0)
      return fail("GetDeviceState", status, EIO);
   if (get.ExecutionState == D3DKMT_DEVICEEXECUTION_ACTIVE)
      return 0;
   fprintf(stderr, "agx_wddm: Windows stopped the device, execution state %d\n",
           (int)get.ExecutionState);
   get.StateType = D3DKMT_DEVICESTATE_PAGE_FAULT;
   if (kmt.GetDeviceState(&get) >= 0)
      fprintf(stderr, "agx_wddm: page fault address 0x%llx flags 0x%x code 0x%x\n",
              (unsigned long long)get.PageFaultState.FaultedVirtualAddress,
              (unsigned)get.PageFaultState.PageFaultFlags,
              (unsigned)get.PageFaultState.FaultErrorCode.DeviceSpecificCode);
   return EIO;
}

/* A job that hangs is ended by Windows after TdrDelay (2 s by default), so a
 * ring full of them is gone before this. */
#define FINISH_MS 120000u
#define CLOSE_MS  10000u

static int
finish_within(struct agx_win32_device *device, uint64_t value, unsigned limit_ms)
{
   uint64_t done;
   int error = wddm_fence_done(device, &done);
   if (error || done >= value)
      return error;

   HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
   if (!event)
      return fail("CreateEvent", 0, EIO);
   error = wddm_fence_wait(device, value, event);
   for (unsigned ms = 0; !error; ms += 1000) {
      const DWORD result = WaitForSingleObject(event, 1000);
      error = wddm_fence_done(device, &done);
      if (error || done >= value)
         break;
      error = result != WAIT_TIMEOUT ? fail("the fence woke too soon", 0, EIO)
              : ms >= limit_ms       ? fail("the GPU does not finish", 0, EIO)
                                     : wddm_check(device);
   }
   CloseHandle(event);
   return error;
}

static int
wddm_fence_finish(struct agx_win32_device *device, uint64_t value)
{
   return finish_within(device, value, FINISH_MS);
}

static int
signal_job(struct agx_win32_device *device)
{
   const UINT64 value = device->value;
   D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
      .ObjectCount = 1,
      .ObjectHandleArray = &device->sync,
      .BroadcastContextCount = 1,
      .BroadcastContextArray = &device->context,
      .MonitoredFenceValueArray = &value,
   };
   NTSTATUS status = kmt_submit.SignalSynchronizationObjectFromGpu2(&signal);
   if (status < 0)
      return fail("SignalSynchronizationObjectFromGpu2", status, EIO);
   device->unsignalled = false;
   return 0;
}

static void
wddm_queue_close(struct agx_win32_device *device)
{
   if (device->context) {
      if (device->unsignalled)
         (void)signal_job(device);
      (void)finish_within(device, device->value, CLOSE_MS);
   }
   destroy_queue(device);
}

/* From here on Windows may have the job, so every failure is EIO, and closing the
 * queue waits for its value. */
static int
submit_and_signal(struct agx_win32_device *device, uint64_t va, uint32_t size,
                  const void *private_data, uint32_t private_size)
{
   D3DKMT_SUBMITCOMMAND submit = {
      .Commands = va,
      .CommandLength = size,
      .BroadcastContextCount = 1,
      .BroadcastContext[0] = device->context,
      .pPrivateDriverData = (void *)private_data,
      .PrivateDriverDataSize = private_size,
   };
   ++device->value;
   device->unsignalled = true;
   NTSTATUS status = kmt_submit.SubmitCommand(&submit);
   if (status < 0)
      return fail("SubmitCommand", status, EIO);
   return signal_job(device);
}

/* A private call to the KMD about this context: the two questions, which change
 * nothing, and the scenes. */
static NTSTATUS
ask(struct agx_win32_device *device, void *data, uint32_t size)
{
   D3DKMT_ESCAPE escape = {
      .hAdapter = device->adapter,
      .hDevice = device->device,
      .Type = D3DKMT_ESCAPE_DRIVERPRIVATE,
      .pPrivateDriverData = data,
      .PrivateDriverDataSize = size,
      .hContext = device->context,
   };
   return kmt_submit.Escape(&escape);
}

/* The page tables the GPU walks are the KMD's. It publishes a mapping there
 * when the allocation is in its pool, which the paging fence does not tell.
 * *missing: not published, and a scheduled job may change that. */
static int
ask_mappings(struct agx_win32_device *device, const struct agx_win32_job *job,
      bool *missing)
{
   const uint32_t limit = APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX;
   const uint32_t most = job->extent_count < limit ? job->extent_count : limit;
   APPLE_AGX_G3_NATIVE_QUERY_BATCH *batch =
      malloc(sizeof(*batch) + most * sizeof(APPLE_AGX_G3_NATIVE_QUERY));
   int error = 0;

   *missing = false;
   if (!batch)
      return ENOMEM;
   APPLE_AGX_G3_NATIVE_QUERY *queries = (APPLE_AGX_G3_NATIVE_QUERY *)(batch + 1);

   for (uint32_t first = 0; first < job->extent_count && !error; first += most) {
      const struct agx_win32_extent *extents = &job->extents[first];
      const uint32_t left = job->extent_count - first;
      const uint32_t count = left < most ? left : most;

      *batch = (APPLE_AGX_G3_NATIVE_QUERY_BATCH){
         .Magic = APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC,
         .Version = APPLE_AGX_G3_NATIVE_QUERY_BATCH_CACHED_VERSION,
         .Bytes = sizeof(*batch) + count * sizeof(*queries),
         .Count = count,
      };
      for (uint32_t i = 0; i < count; ++i)
         queries[i] = (APPLE_AGX_G3_NATIVE_QUERY){
            .Magic = APPLE_AGX_G3_NATIVE_QUERY_MAGIC,
            .Version = APPLE_AGX_G3_NATIVE_QUERY_CACHED_VERSION,
            .Bytes = sizeof(*queries),
            .Allocation = extents[i].alloc->handle,
            .GpuVa = extents[i].va,
            .AllocationBytes = extents[i].alloc->size,
            .Write = extents[i].write,
            .Reserved2 = *extents[i].token,
         };

      NTSTATUS status = ask(device, batch, batch->Bytes);
      if (status < 0) {
         error = refused("the question about the mappings", status);
      } else if (batch->Ready == 1) {
         for (uint32_t i = 0; i < count; ++i)
            *extents[i].token = queries[i].Reserved2;
      } else {
         const APPLE_AGX_G3_NATIVE_QUERY *q =
            &queries[batch->FailedIndex < count ? batch->FailedIndex : 0];
         *missing = q->Reason >= AppleAgxG3WalkNoRoot &&
                    q->Reason <= AppleAgxG3WalkTailShort;
         fprintf(stderr, "agx_wddm: the mapping at 0x%llx, 0x%llx bytes, is not in the "
                         "GPU page tables: reason 0x%x at 0x%llx\n",
                 (unsigned long long)q->GpuVa, (unsigned long long)q->AllocationBytes,
                 (unsigned)q->Reason, (unsigned long long)q->FailedVa);
         error = ENOMEM;
      }
   }
   free(batch);
   return error;
}

static int
wddm_prove(struct agx_win32_device *device, const struct agx_win32_job *job)
{
   bool missing;
   int error;

   if (!device->context)
      return ENODEV;
   error = ask_mappings(device, job, &missing);
   if (error && missing) {
      /* Page table updates can wait until the device is scheduled. An empty
       * job, which the KMD completes on the CPU, schedules it. */
      const APPLE_AGX_G4_TOUCH touch = {APPLE_AGX_G4_TOUCH_MAGIC, sizeof(touch)};
      error = submit_and_signal(device, job->command_va, sizeof(uint32_t), &touch,
                                sizeof(touch));
      if (!error)
         error = finish_within(device, device->value, FINISH_MS);
      if (!error)
         error = ask_mappings(device, job, &missing);
   }
   return error;
}

static int
wddm_scene_acquire(struct agx_win32_device *device, const APPLE_AGX_G4_NATIVE_RENDER *render,
                   struct agx_win32_scene *scene)
{
   APPLE_AGX_G3_PRIVATE_REQUEST request = {
      .Magic = APPLE_AGX_G3_PRIVATE_MAGIC,
      .Version = APPLE_AGX_G3_PRIVATE_VERSION,
      .Bytes = sizeof(request),
      .Operation = APPLE_AGX_G3_PRIVATE_ACQUIRE,
      .Width = render->WidthPx,
      .Height = render->HeightPx,
      .UtileWidth = render->UtileWidthPx,
      .UtileHeight = render->UtileHeightPx,
      .Layers = render->Layers,
      .Samples = render->Samples,
   };
   static_assert(sizeof(request.Ranges) == sizeof(scene->ranges), "one layout");

   NTSTATUS status = ask(device, &request, sizeof(request));
   if (status == STATUS_BUSY_)
      return EBUSY;
   if (status == STATUS_RESOURCES_)
      return ENOMEM;
   if (status == STATUS_HARDWARE_)
      return fail("the scene of a render", status, EIO);
   if (status < 0)
      return refused("the scene of a render", status);
   if (!request.ManagerId || !request.ManagerGeneration || !request.SceneId ||
       !request.SceneGeneration)
      return fail("a scene without a name", status, EIO);
   scene->lease = (APPLE_AGX_G4_PRIVATE_LEASE){request.ManagerId, request.ManagerGeneration,
                                               request.SceneId, request.SceneGeneration};
   memcpy(scene->ranges, request.Ranges, sizeof(scene->ranges));
   return 0;
}

static int
wddm_scene_release(struct agx_win32_device *device, const APPLE_AGX_G4_PRIVATE_LEASE *lease)
{
   APPLE_AGX_G3_PRIVATE_REQUEST request = {
      .Magic = APPLE_AGX_G3_PRIVATE_MAGIC,
      .Version = APPLE_AGX_G3_PRIVATE_VERSION,
      .Bytes = sizeof(request),
      .Operation = APPLE_AGX_G3_PRIVATE_RELEASE,
      .ManagerId = lease->ManagerId,
      .ManagerGeneration = lease->ManagerGeneration,
      .SceneId = lease->SceneId,
      .SceneGeneration = lease->SceneGeneration,
   };
   NTSTATUS status = ask(device, &request, sizeof(request));
   /* Busy: the KMD has it back and frees it later. */
   return status < 0 && status != STATUS_BUSY_
             ? fail("the return of a scene", status, EIO) : 0;
}

/* Would the KMD accept this envelope? It answers without a job. */
static int
preflight(struct agx_win32_device *device, const struct agx_win32_job *job)
{
   APPLE_AGX_G4_PREFLIGHT question = {
      .Magic = APPLE_AGX_G4_PREFLIGHT_MAGIC,
      .Version = APPLE_AGX_G4_PREFLIGHT_VERSION,
      .Bytes = sizeof(question),
      .PrivateBytes = job->private_size,
      .CommandVa = job->command_va,
      .CommandBytes = job->command_size,
   };
   if (job->private_size > sizeof(question.Private))
      return EINVAL;
   memcpy(question.Private, job->private_data, job->private_size);

   NTSTATUS status = ask(device, &question, sizeof(question));
   if (status < 0)
      return refused("the question about the envelope", status);
   if (question.Ready == 1 && !question.Status &&
       question.ParseResult == AppleAgxG4ParseOk)
      return 0;
   fprintf(stderr, "agx_wddm: the KMD refuses the envelope: status 0x%x parse %u "
                   "access %u.%u at 0x%llx, 0x%x bytes, write %u\n",
           question.Status, question.ParseResult, question.Failure.Subsite,
           question.Failure.Kind, (unsigned long long)question.Failure.Va,
           question.Failure.Bytes, question.Failure.Write);
   return EINVAL;
}

static int
wddm_submit(struct agx_win32_device *device, const struct agx_win32_job *job,
            uint64_t *value)
{
   int error = preflight(device, job);
   if (!error && device->mode == AGX_WIN32_SUBMIT_CHECK)
      error = fail(AGX_WIN32_CHECKED, 0, ENODEV);
   if (!error)
      error = submit_and_signal(device, job->command_va, job->command_size,
                                job->private_data, job->private_size);
   if (!error)
      *value = device->value;
   return error;
}

static void
wddm_close(struct agx_win32_device *device)
{
   destroy_queue(device);
   (void)wddm_release(device);
   if (device->paging_queue) {
      D3DDDI_DESTROYPAGINGQUEUE queue = {device->paging_queue};
      (void)kmt.DestroyPagingQueue(&queue);
   }
   if (device->device) {
      D3DKMT_DESTROYDEVICE destroy = {device->device};
      (void)kmt.DestroyDevice(&destroy);
   }
   close_adapter(device->adapter);
   free(device);
}

static int
wddm_open(struct agx_win32_device **out, struct agx_win32_info *out_info)
{
   AGX_WIN32_DEVICE_INFO info;
   NTSTATUS status;

   if (!InitOnceExecuteOnce(&kmt_once, load_thunks, NULL, NULL))
      return ENOSYS;
   struct agx_win32_device *device = calloc(1, sizeof(*device));
   if (!device)
      return ENOMEM;
   device->mode = agx_win32_backend_submit_mode();
   if (device->mode != AGX_WIN32_SUBMIT_NONE &&
       !InitOnceExecuteOnce(&kmt_submit_once, load_submit_thunks, NULL, NULL)) {
      free(device);
      return ENOSYS;
   }
   device->adapter = find_adapter(&info);
   if (!device->adapter) {
      free(device);
      return ENODEV;
   }

   /* 0/0 until the KMD has read the topology at the first power-on. */
   if (!info.CoreMask || !info.CoresPerCluster || info.CoresPerCluster > 32) {
      wddm_close(device);
      return fail("the core topology is not known yet", 0, ENODEV);
   }

   D3DKMT_CREATEDEVICE create = {.hAdapter = device->adapter};
   status = kmt.CreateDevice(&create);
   if (status < 0) {
      wddm_close(device);
      return refused("CreateDevice", status);
   }
   device->device = create.hDevice;

   D3DKMT_CREATEPAGINGQUEUE queue = {
      .hDevice = device->device,
      .Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL,
   };
   status = kmt.CreatePagingQueue(&queue);
   if (status < 0) {
      wddm_close(device);
      return refused("CreatePagingQueue", status);
   }
   device->paging_queue = queue.hPagingQueue;
   device->paging_sync = queue.hSyncObject;
   device->paging_fence = queue.FenceValueCPUVirtualAddress;
   if (!device->paging_fence) {
      wddm_close(device);
      return fail("no paging fence address", 0, ENODEV);
   }

   uint64_t limit = info.Classes[0].MaximumBytes & ~(ADMISSION_ALLOCATION_ALIGNMENT - 1);
   *out_info = (struct agx_win32_info){
      .cores_per_cluster = info.CoresPerCluster,
      .core_mask = info.CoreMask,
      .soft_faults = info.Features & AGX_WIN32_DEVICE_FEATURE_SOFT_FAULTS,
      .free_depth = info.Features & AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH,
      .submit = device->mode != AGX_WIN32_SUBMIT_NONE,
      .render = device->mode == AGX_WIN32_SUBMIT_CHECK ||
                device->mode == AGX_WIN32_SUBMIT_RENDER,
      /* the description holds the size as a 32-bit width */
      .max_bo_size = limit < 0xffff0000u ? limit : 0xffff0000u,
   };
   *out = device;
   return 0;
}

static int
destroy(struct agx_win32_device *device, D3DKMT_HANDLE handle)
{
   D3DKMT_DESTROYALLOCATION2 request = {
      .hDevice = device->device,
      .phAllocationList = &handle,
      .AllocationCount = 1,
   };
   NTSTATUS status = kmt.DestroyAllocation2(&request);
   return status < 0 ? fail("DestroyAllocation2", status, EIO) : 0;
}

/* Residency is held until the allocation is destroyed. The current budget is
 * not the most VidMm can give: CantTrimFurther asks for the rest once. */
static int
make_resident(struct agx_win32_device *device, D3DKMT_HANDLE handle)
{
   NTSTATUS status = 0;

   for (unsigned last = 0; last < 2; ++last) {
      D3DDDI_MAKERESIDENT request = {
         .hPagingQueue = device->paging_queue,
         .NumAllocations = 1,
         .AllocationList = &handle,
         .Flags.CantTrimFurther = last,
      };
      status = kmt.MakeResident(&request);
      if (status >= 0)
         return wait_paging(device, status, request.PagingFenceValue);
      if (status != STATUS_NO_MEMORY_ && status != STATUS_NO_VIDEO_)
         break;
   }
   return refused("MakeResident", status);
}

/* Everything the kernel driver sees of a call it refused. */
static void
print_create(const D3DKMT_CREATEALLOCATION *create)
{
   const D3DDDI_ALLOCATIONINFO2 *info = create->pAllocationInfo2;
   const ADMISSION_WIN32_ALLOCATION_CREATE *data = info->pPrivateDriverData;
   const ADMISSION_ALLOCATION_DESCRIPTION *a = &data->Allocation;

   fprintf(stderr,
           "agx_wddm: refused allocation: device 0x%x flags 0x%x resource 0x%x+%u "
           "count %u info-flags 0x%x sysmem %p private %u magic 0x%x version %u "
           "bytes %u class %u access 0x%x size 0x%llx width 0x%x height %u pitch 0x%x "
           "format %u type %u cpu %u\n",
           create->hDevice, *(const UINT *)&create->Flags, create->hResource,
           create->PrivateDriverDataSize, create->NumAllocations, info->Flags.Value,
           (void *)info->pSystemMem, info->PrivateDriverDataSize, data->Magic,
           data->Version, data->Bytes, data->ClassId, data->Flags,
           (unsigned long long)a->Size, a->Width, a->Height, a->Pitch,
           (unsigned)a->Format, (unsigned)a->Type, a->CpuVisible);
}

static int
wddm_alloc(struct agx_win32_device *device, uint64_t size,
           struct agx_win32_alloc **out)
{
   /* The kernel driver takes whole 64 KiB units only (EXP3298), although the
    * device info says 16 KiB. The rest of the unit is never mapped. */
   unsigned long long unit_size;
   if (!AdmissionAllocationAlign64K(size, &unit_size) || unit_size > UINT32_MAX)
      return EINVAL;
   size = unit_size;

   ADMISSION_WIN32_ALLOCATION_CREATE description = {
      .Magic = ADMISSION_WIN32_ALLOCATION_MAGIC,
      .Version = ADMISSION_WIN32_ALLOCATION_VERSION,
      .Bytes = sizeof(description),
      .ClassId = AgxWin32BufferClassGeneral,
      .Flags = AppleAgxWin32BufferCpuRead | AppleAgxWin32BufferCpuWrite |
               AppleAgxWin32BufferGpuRead | AppleAgxWin32BufferGpuWrite,
   };
   if (!AdmissionAllocationDescribe((unsigned)size, 1, 1,
                                    ADMISSION_WIN32_ALLOCATION_STAGING_CPUVISIBLE,
                                    ADMISSION_WIN32_ALLOCATION_FORMAT_A8, 1,
                                    &description.Allocation))
      return EINVAL;

   struct agx_win32_alloc *alloc = calloc(1, sizeof(*alloc));
   if (!alloc)
      return ENOMEM;

   D3DDDI_ALLOCATIONINFO2 info = {
      .pPrivateDriverData = &description,
      .PrivateDriverDataSize = sizeof(description),
   };
   D3DKMT_CREATEALLOCATION create = {
      .hDevice = device->device,
      .NumAllocations = 1,
      .pAllocationInfo2 = &info,
   };
   NTSTATUS status = kmt.CreateAllocation2(&create);
   int error = 0;
   if (status < 0) {
      error = refused("CreateAllocation2", status);
      print_create(&create);
   } else if (!info.hAllocation) {
      error = fail("CreateAllocation2 without a handle", status, ENODEV);
   } else {
      error = make_resident(device, info.hAllocation);
   }

   if (error) {
      /* A failed call may still have returned a handle. */
      if (info.hAllocation && destroy(device, info.hAllocation))
         error = EIO;
      free(alloc);
      return error;
   }
   alloc->handle = info.hAllocation;
   alloc->size = size;
   *out = alloc;
   return 0;
}

static int
wddm_free(struct agx_win32_device *device, struct agx_win32_alloc *alloc)
{
   int error = 0;

   if (alloc->locked) {
      D3DKMT_UNLOCK2 unlock = {device->device, alloc->handle};
      NTSTATUS status = kmt.Unlock2(&unlock);
      if (status < 0)
         error = fail("Unlock2", status, EIO);
   }
   if (destroy(device, alloc->handle))
      error = EIO;
   free(alloc);
   return error;
}

static int
wddm_cpu_map(struct agx_win32_device *device, struct agx_win32_alloc *alloc,
             void **address)
{
   D3DKMT_LOCK2 lock = {.hDevice = device->device, .hAllocation = alloc->handle};
   NTSTATUS status = kmt.Lock2(&lock);

   if (status < 0)
      return refused("Lock2", status);
   alloc->locked = true;
   if (!lock.pData)
      return fail("Lock2 without an address", status, ENOMEM);
   *address = lock.pData;
   return 0;
}

static int
wddm_reserve(struct agx_win32_device *device)
{
   for (unsigned i = 0; i < AGX_WIN32_VA_COUNT; ++i) {
      D3DDDI_RESERVEGPUVIRTUALADDRESS request = {
         .hAdapter = device->adapter,
         .BaseAddress = agx_win32_va_ranges[i].base,
         .Size = agx_win32_va_ranges[i].size,
      };
      NTSTATUS status = kmt.ReserveGpuVirtualAddress(&request);
      if (status < 0) {
         fail("ReserveGpuVirtualAddress", status, 0);
         return wddm_release(device) ? EIO : EBUSY;
      }
      ++device->reserved;
      if (request.VirtualAddress != agx_win32_va_ranges[i].base)
         return fail("reservation at another address", status, EIO);
   }
   return 0;
}

static int
map_request(struct agx_win32_device *device, const char *what,
            D3DDDI_MAPGPUVIRTUALADDRESS *request)
{
   const UINT64 va = request->BaseAddress;

   request->hPagingQueue = device->paging_queue;
   NTSTATUS status = kmt.MapGpuVirtualAddress(request);
   if (status < 0)
      return refused(what, status);
   if (request->VirtualAddress != va)
      return fail("mapping at another address", status, EIO);
   return wait_paging(device, status, request->PagingFenceValue);
}

static int
wddm_map(struct agx_win32_device *device, struct agx_win32_alloc *alloc,
         uint64_t va, uint64_t offset, uint64_t size, bool write, bool execute)
{
   D3DDDI_MAPGPUVIRTUALADDRESS request = {
      .BaseAddress = va,
      .hAllocation = alloc->handle,
      .OffsetInPages = offset >> 12,
      .SizeInPages = size >> 12,
      .Protection.Write = write,
      .Protection.Execute = execute,
   };
   return map_request(device, "MapGpuVirtualAddress", &request);
}

static int
wddm_unmap(struct agx_win32_device *device, uint64_t va, uint64_t size)
{
   D3DDDI_MAPGPUVIRTUALADDRESS request = {
      .BaseAddress = va,
      .SizeInPages = size >> 12,
      .Protection.NoAccess = 1,
   };
   int error = map_request(device, "MapGpuVirtualAddress(NoAccess)", &request);
   /* The memory behind a mapping that stays must not be freed. */
   return error ? EIO : 0;
}

const struct agx_win32_backend agx_win32_backend_wddm = {
   .open = wddm_open,
   .close = wddm_close,
   .alloc = wddm_alloc,
   .free = wddm_free,
   .cpu_map = wddm_cpu_map,
   .reserve = wddm_reserve,
   .release = wddm_release,
   .map = wddm_map,
   .unmap = wddm_unmap,
   .queue_open = wddm_queue_open,
   .queue_close = wddm_queue_close,
   .prove = wddm_prove,
   .scene_acquire = wddm_scene_acquire,
   .scene_release = wddm_scene_release,
   .submit = wddm_submit,
   .fence_finish = wddm_fence_finish,
   .fence_done = wddm_fence_done,
   .fence_wait = wddm_fence_wait,
   .fence_signal = wddm_fence_signal,
   .check = wddm_check,
};
