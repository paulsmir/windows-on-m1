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
 * ever submitted, as DRM keeps them.
 *
 * Submission gets a third one. The model of the kernel driver follows the DDI
 * bodies, not only their validators; prepare-honeykrisp.py (DDI_RULES) checks
 * that the lines it repeats are still there. Whatever reaches SubmitCommand must
 * be a job that the driver accepts, and until the fence of the job is reached
 * nothing it could use may be unmapped, freed or written over. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "agx_win32_backend.h"
#include "agx_win32_backend_wddm.h"
#include "agx_win32_inspect.h"
#include "agx_win32_kernel.h"
#include "agx_win32_submit.h"
#include "agx_win32_sync.h"
#include "apple_agx_g3_copy_abi.h"
#include "apple_agx_g3_copy_query_receipt.h"
#include "apple_agx_g3_private_abi.h"
#include "apple_agx_g4_builder.h"
#include "apple_agx_g4_preflight.h"
#include "apple_agx_render_template_rebase.h"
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
#define RESOURCES_ ((NTSTATUS)0xc000009aL)
#define BUSY_      ((NTSTATUS)0x80000011L)
#define ADAPTER    0x100u /* + 0 software, 1 foreign, 2 ours */

static unsigned seed, calls, fail_at;
static const char *failed = "";
static bool destroy_failed;
static NTSTATUS fail_status;

/* A render as it reaches the kernel driver. */
struct render_envelope {
   APPLE_AGX_G4_PRIVATE_HEADER_V3 header;
   struct {
      APPLE_AGX_G4_NATIVE_HEADER list_header;
      APPLE_AGX_G4_ATTACHMENT list[APPLE_AGX_G4_MAX_ATTACHMENTS];
      uint8_t rest[sizeof(APPLE_AGX_G4_NATIVE_HEADER) + sizeof(APPLE_AGX_G4_NATIVE_RENDER)];
   } native; /* with fewer attachments the render follows them at once */
};
static_assert(sizeof(struct render_envelope) == 200 + 496, "no padding");

/* The model */
static struct {
   int adapters, devices, queues;
   struct { bool used, resident, locked; uint64_t size, ready; void *data; } allocs[128];
   struct { uint64_t base, size; } ranges[8];
   struct { uint64_t va, offset; unsigned alloc; bool write, execute, published; } pages[4096];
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
   /* submission */
   int contexts;
   bool late;              /* mappings are published when a job is scheduled */
   bool unsignalled;       /* a job without its signal yet */
   uint64_t signalled;     /* the last value the GPU was told to write */
   struct job {
      uint64_t value, scene; /* the scene of a render */
      bool touch;
      unsigned size;
      union {
         APPLE_AGX_G4_PRIVATE_HEADER base;
         APPLE_AGX_G4_COMPUTE_ENVELOPE envelope;
         struct render_envelope render;
      };
   } jobs[128];
   unsigned job_count, job_total, touches, renders;
   APPLE_AGX_G4_COMPUTE_ENVELOPE last;
   struct render_envelope last_render;
   /* the storage of renders: what the kernel driver gives and takes back */
   struct scene {
      uint64_t id; /* 0: free */
      bool queued, released;
      unsigned width, height, utile_width, utile_height;
      APPLE_AGX_G4_PROCESS_RANGE ranges[9];
   } scenes[64];
   uint8_t units[448];     /* of 64 KiB in the private window, below the heap */
   uint64_t manager, next_scene;
   unsigned acquired, refused_scenes;
   unsigned clusters; /* 0: not read yet, larger scenes */
   bool busy;              /* some requests meet a running job */
   unsigned render_refusals; /* that the layer should have made itself */
   struct { uint64_t token, va, size; unsigned alloc; bool write; } proofs[512];
   unsigned proof_count;
   uint64_t next_token;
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

static void model_reach(uint64_t value);

static NTSTATUS APIENTRY
WaitFromCpu(const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *args)
{
   INJECT("WaitForSynchronizationObjectFromCpu", false);
   if (args->ObjectHandleArray[0] == 0x302) {
      CHECK(args->ObjectCount == 1 && args->hAsyncEvent && args->FenceValueArray[0] &&
            model.fences == 1);
      if (model.finish_waits && (uint64_t)model.fence < args->FenceValueArray[0])
         model_reach(args->FenceValueArray[0]);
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

/* Nothing may change under a running job, except when an earlier wait failed. */
static void
no_job_runs(void)
{
   for (unsigned i = 0; i < model.job_count; ++i)
      CHECK(model.jobs[i].touch || (fail_at && calls >= fail_at) ||
            model.state != D3DKMT_DEVICEEXECUTION_ACTIVE);
}

static NTSTATUS APIENTRY
DestroyAllocation2(const D3DKMT_DESTROYALLOCATION2 *args)
{
   unsigned i = alloc_index(args->phAllocationList[0]);
   CHECK(args->AllocationCount == 1 && !args->hResource && !model.allocs[i].locked);
   /* only a refused release of the ranges may leave it mapped */
   for (unsigned p = 0; p < model.page_count; ++p)
      CHECK(model.pages[p].alloc != i || destroy_failed);
   no_job_runs();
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
   for (unsigned i = 0; i < model.proof_count;)
      if (model.proofs[i].va < va + size && va < model.proofs[i].va + model.proofs[i].size)
         model.proofs[i] = model.proofs[--model.proof_count];
      else
         ++i;
   for (unsigned p = 0; p < model.page_count;)
      if (model.pages[p].va - va < size) {
         no_job_runs();
         model.pages[p] = model.pages[--model.page_count];
      } else {
         ++p;
      }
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
         model.pages[model.page_count].published = !model.late;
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

static unsigned
page_at(uint64_t va)
{
   for (unsigned p = 0; p < model.page_count; ++p)
      if (va - model.pages[p].va < PAGE)
         return p;
   return ~0u;
}

static void
model_reach(uint64_t value)
{
   model.fence = (LONG64)value;
   for (unsigned i = 0; i < model.job_count;) {
      const struct job *job = &model.jobs[i];
      if (value != UINT64_MAX && (!job->value || job->value > value)) {
         ++i;
         continue;
      }
      if (!job->touch && value != UINT64_MAX) {
         /* its command is still what was submitted */
         const uint64_t va = job->base.CommandVa;
         const unsigned p = page_at(va);
         CHECK(p != ~0u);
         const uint8_t *data = model.allocs[model.pages[p].alloc].data;
         CHECK(!memcmp(data + model.pages[p].offset + (va - model.pages[p].va),
                       (const uint8_t *)&job->base + job->base.HeaderBytes,
                       job->base.CommandBytes));
      }
      for (unsigned s = 0; s < 64 && job->scene; ++s)
         if (model.scenes[s].id == job->scene)
            model.scenes[s].queued = false;
      model.jobs[i] = model.jobs[--model.job_count];
   }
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

/* AdmissionDdiCreateContext and AdmissionObjectsCreateContext */
static NTSTATUS APIENTRY
CreateContextVirtual(D3DKMT_CREATECONTEXTVIRTUAL *args)
{
   APPLE_AGX_U32 generation;
   APPLE_AGX_BOOL transport;
   INJECT("CreateContextVirtual", false);
   CHECK(args->hDevice == 0x200 && !*(const UINT *)&args->Flags && model.fences == 1);
   if (AdmissionWin32ContextCreateValidate(args->pPrivateDriverData,
                                           args->PrivateDriverDataSize, 0, 0, &generation,
                                           &transport) != AdmissionWin32TransportSuccess ||
       args->NodeOrdinal != 0 || args->EngineAffinity != 1)
      return REFUSED;
   CHECK(transport && !model.contexts); /* one, so one generation */
   ++model.contexts;
   args->hContext = 0x500;
   return 0;
}

static NTSTATUS APIENTRY
DestroyContext(const D3DKMT_DESTROYCONTEXT *args)
{
   CHECK(args->hContext == 0x500 && model.contexts == 1 && model.fences == 1);
   no_job_runs();
   /* A job without its signal still runs: the close waits for it too. */
   if (!strcmp(failed, "SignalSynchronizationObjectFromGpu2"))
      for (unsigned i = 0; i < model.job_count; ++i)
         CHECK(model.jobs[i].touch);
   INJECT("DestroyContext", true);
   --model.contexts;
   /* AdmissionGpuvaG3PrivateCloseContext takes the scenes that nothing uses. */
   memset(model.scenes, 0, sizeof(model.scenes));
   memset(model.units, 0, sizeof(model.units));
   model.manager = 0;
   return 0;
}

/* What the page tables of the GPU show. The envelope is read by the CPU through
 * the mapping, published or not. */
static int
model_access(void *unused, unsigned long long va, unsigned bytes, int write,
             APPLE_AGX_G4_ACCESS_KIND kind, unsigned ordinal)
{
   (void)unused, (void)ordinal;
   if (!bytes || (va < APPLE_AGX_G4_PRIVATE_VA_BASE + APPLE_AGX_G4_PRIVATE_VA_BYTES &&
                  va + bytes > APPLE_AGX_G4_PRIVATE_VA_BASE))
      return 0;
   for (uint64_t at = va & ~(uint64_t)(PAGE - 1); at < va + bytes; at += PAGE) {
      const unsigned p = page_at(at);
      if (p == ~0u || (write && !model.pages[p].write) ||
          (kind != AppleAgxG4AccessCpuEnvelope && !model.pages[p].published))
         return 0;
   }
   return !write || kind != AppleAgxG4AccessCpuEnvelope;
}

static APPLE_AGX_G4_PARSE_RESULT
model_parse(const void *data, unsigned bytes, uint64_t va, unsigned command_bytes,
            APPLE_AGX_G4_FAILURE *failure)
{
   APPLE_AGX_G4_COMPUTE_VIEW view;
   return AppleAgxG4ParseComputeFlagsEx(data, bytes, bytes, va, command_bytes,
                                        AGX_WIN32_PREEMPT_BYTES, 0, model_access, NULL, &view,
                                        failure);
}

static bool
scene_geometry(struct scene *s, const APPLE_AGX_G3_PRIVATE_REQUEST *q)
{
   return s->width == q->Width && s->height == q->Height &&
          s->utile_width == q->UtileWidth && s->utile_height == q->UtileHeight;
}

static void
scene_free(struct scene *s)
{
   for (unsigned i = 3; i < 9; ++i)
      memset(&model.units[(s->ranges[i].Va - APPLE_AGX_G4_PRIVATE_VA_BASE) / 0x10000], 0,
             s->ranges[i].Bytes / 0x10000);
   memset(s, 0, sizeof(*s));
}

/* A run of free units, or 448. */
static unsigned
find_units(unsigned count)
{
   for (unsigned first = 2, run = 0; first < 448; ++first) {
      run = model.units[first] ? 0 : run + 1;
      if (run == count)
         return first + 1 - count;
   }
   return 448;
}

/* AdmissionGpuvaG3PrivateEscape. The manager has 66 of the 246 units a process may
 * always have; a scene that was given back is kept and used again. */
static NTSTATUS
private_scene(APPLE_AGX_G3_PRIVATE_REQUEST *q, unsigned size)
{
   static const APPLE_AGX_G4_PROCESS_RANGE none[9];
   if (size != sizeof(*q) || q->Version != 1 || q->Bytes != sizeof(*q) || q->Reserved[0] ||
       q->Reserved[1] || memcmp(q->Ranges, none, sizeof(none)))
      return REFUSED;
   if (q->Operation == APPLE_AGX_G3_PRIVATE_RELEASE) {
      if (q->Width || q->Height || q->UtileWidth || q->UtileHeight || q->Layers || q->Samples ||
          !q->SceneId || q->SceneId != q->SceneGeneration || q->ManagerId != 77 ||
          q->ManagerGeneration != model.manager)
         return REFUSED;
      for (unsigned s = 0; s < 64; ++s)
         if (model.scenes[s].id == q->SceneId) {
            /* A released scene is refused at SubmitCommandVirtual, which may still
             * come for a job that Windows holds back; and nobody gives twice. */
            CHECK(!model.scenes[s].queued && !model.scenes[s].released);
            model.scenes[s].released = true;
            return s % 5 ? 0 : BUSY_; /* the driver owns it again in both cases */
         }
      return REFUSED;
   }
   if (q->Operation != APPLE_AGX_G3_PRIVATE_ACQUIRE || q->SceneId || q->SceneGeneration ||
       q->Width > 16384 || q->Height > 16384 || q->Layers != 1 ||
       (q->Samples != 1 && q->Samples != 2 && q->Samples != 4) || q->UtileWidth > 32 ||
       q->UtileHeight > 32 || q->ManagerId || q->ManagerGeneration)
      return REFUSED;
   /* The root of the process exists once its mappings are proven. */
   CHECK(model.proof_count);

   struct scene *scene = NULL;
   for (unsigned s = 0; s < 64 && !scene; ++s)
      if (model.scenes[s].id && model.scenes[s].released && scene_geometry(&model.scenes[s], q))
         scene = &model.scenes[s];
   if (!scene) {
      const APPLE_AGX_G4_NATIVE_RENDER render = {
         .WidthPx = q->Width, .HeightPx = q->Height, .Layers = 1, .Samples = 1,
         .UtileWidthPx = q->UtileWidth, .UtileHeightPx = q->UtileHeight};
      unsigned required[9], units = 0, used = 66;
      if (!AppleAgxG4SceneRequiredBytes(&render, model.clusters, required))
         return REFUSED;
      if (model.busy && model.job_count && model.next_token % 3 == 0) {
         ++model.refused_scenes;
         return BUSY_;
      }
      for (unsigned i = 3; i < 9; ++i)
         units += required[i] / 0x10000;
      for (unsigned s = 0; s < 64; ++s)
         if (model.scenes[s].id && model.scenes[s].released)
            scene_free(&model.scenes[s]); /* another geometry: out of the cache */
      for (unsigned u = 0; u < 448; ++u)
         used += model.units[u];
      if (used + units > 246) {
         ++model.refused_scenes;
         return RESOURCES_;
      }
      scene = model.scenes;
      while (scene->id)
         ++scene;
      CHECK(scene < model.scenes + 64);
      scene->width = q->Width;
      scene->height = q->Height;
      scene->utile_width = q->UtileWidth;
      scene->utile_height = q->UtileHeight;
      const uint64_t base = APPLE_AGX_G4_PRIVATE_VA_BASE;
      scene->ranges[0] = (APPLE_AGX_G4_PROCESS_RANGE){base, 0x10000, 0};
      scene->ranges[1] = (APPLE_AGX_G4_PROCESS_RANGE){base + 0x10000, 0x10000, 0};
      scene->ranges[2] = (APPLE_AGX_G4_PROCESS_RANGE){base + 0x01c00000, 0x400000, 0};
      for (unsigned i = 3; i < 9; ++i) {
         const unsigned first = find_units(required[i] / 0x10000);
         CHECK(first < 448);
         memset(&model.units[first], 1, required[i] / 0x10000);
         scene->ranges[i] =
            (APPLE_AGX_G4_PROCESS_RANGE){base + first * 0x10000ull, required[i], 0};
      }
   }
   if (!model.manager)
      model.manager = 5;
   scene->released = false;
   scene->id = ++model.next_scene;
   ++model.acquired;
   q->ManagerId = 77;
   q->ManagerGeneration = model.manager;
   q->SceneId = q->SceneGeneration = scene->id;
   memcpy(q->Ranges, scene->ranges, sizeof(q->Ranges));
   return 0;
}

/* AdmissionG4PrivateGraphAccess */
static int
scene_access(void *context, unsigned long long va, unsigned bytes, int write,
             APPLE_AGX_G4_ACCESS_KIND kind, unsigned ordinal)
{
   const struct scene *scene = context;
   if (kind == AppleAgxG4AccessProcess)
      return ordinal < 9 && va == scene->ranges[ordinal].Va &&
             bytes == scene->ranges[ordinal].Bytes && write;
   return model_access(NULL, va, bytes, write, kind, ordinal);
}

/* AdmissionG4PreflightLocked for version 3; the submission repeats it. */
static struct scene *
render_check(const void *data, unsigned bytes, uint64_t va, unsigned command_bytes,
             APPLE_AGX_G4_SUBMIT_VIEW *view, unsigned *result, APPLE_AGX_G4_FAILURE *failure)
{
   APPLE_AGX_G4_PRIVATE_HEADER_V3 header;
   APPLE_AGX_G4_NATIVE_RENDER render;
   APPLE_AGX_G4_ATTACHMENT output;
   struct scene *scene = NULL;
   if (bytes < sizeof(header))
      return NULL;
   memcpy(&header, data, sizeof(header));
   if (header.Lease.ManagerId != 77 || header.Lease.ManagerGeneration != model.manager)
      return NULL;
   for (unsigned s = 0; s < 64; ++s)
      if (model.scenes[s].id && model.scenes[s].id == header.Lease.SceneId)
         scene = &model.scenes[s];
   if (!scene || scene->id != header.Lease.SceneGeneration || scene->released || scene->queued)
      return NULL;
   *result = AppleAgxG4ParseSubmitComputeFlagsEx(data, bytes, bytes, va, command_bytes,
                                                 AGX_WIN32_PREEMPT_BYTES, 0, scene_access, scene,
                                                 view, failure);
   if (*result != AppleAgxG4ParseOk || view->RenderBytes != sizeof(render))
      return NULL;
   memcpy(&render, view->Render, sizeof(render));
   if (render.WidthPx != scene->width || render.HeightPx != scene->height ||
       render.UtileWidthPx != scene->utile_width || render.UtileHeightPx != scene->utile_height ||
       render.Layers != 1 || !AppleAgxG4SceneHoldsRender(&render, model.clusters, scene->ranges) ||
       memcmp(view->Process, scene->ranges, sizeof(scene->ranges)) ||
       !view->AttachmentCount || view->AttachmentCount > APPLE_AGX_G4_MAX_ATTACHMENTS)
      return NULL;
   memcpy(&output, view->Attachments, sizeof(output)); /* AdmissionG4ResolveOutput */
   if (!model_access(NULL, output.Pointer, (unsigned)output.Size, 1, AppleAgxG4AccessAttachment,
                     0))
      return NULL;
   return scene;
}

/* What BeginJob does with the job; a refusal there fails the job on the bench. */
static void
render_build(const APPLE_AGX_G4_SUBMIT_VIEW *view)
{
   static void *arena;
   static APPLE_AGX_EXP208_RELOCATION_OBJECT
      objects[APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT];
   APPLE_AGX_RENDER_TEMPLATE_ROOTS roots;
   const unsigned bytes = AppleAgxRenderTemplateBytes();
   unsigned step = 0;
   if (!arena)
      arena = malloc(bytes);
   CHECK(arena && AppleAgxRenderTemplateMaterialize(arena, bytes, &roots));
   CHECK(AppleAgxRenderTemplateBuildRelocationObjectsRebased(
      arena, bytes, 0x800000000ull, 0x1503800000ull, 0x1503800000ull, bytes, objects,
      APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &roots));
   /* the two rules of a builder without the feature */
   APPLE_AGX_G4_NATIVE_RENDER render;
   memcpy(&render, view->Render, sizeof(render));
   if (!(model.info.Features & AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH) &&
       (render.Depth.Base || render.Stencil.Base))
      CHECK(render.IspZlsPixels == ((render.WidthPx - 1u) | (render.HeightPx - 1u) << 15) &&
            (render.Depth.Base || view->ColorFormat != APPLE_AGX_G4_COLOR_NONE));
   const bool built = AppleAgxG4BuildTa3dEx(view, arena, bytes, 1, objects,
                                            APPLE_AGX_RENDER_TEMPLATE_RUNTIME_OBJECT_COUNT, &step);
   if (!built)
      printf("the builder of the kernel driver refuses the job: step %u\n", step);
   CHECK(built);
}

/* AdmissionGpuvaG3NativeQueryEscape, version 3 */
static NTSTATUS
native_query(APPLE_AGX_G3_NATIVE_QUERY *q)
{
   if (q->Magic != APPLE_AGX_G3_NATIVE_QUERY_MAGIC ||
       q->Version != APPLE_AGX_G3_NATIVE_QUERY_CACHED_VERSION ||
       q->Reserved > APPLE_AGX_G3_NATIVE_QUERY_POOL_ONLY || q->Bytes != sizeof(*q) ||
       !q->Allocation || !q->GpuVa || q->GpuVa & 0xffff || q->GpuVa >= 1ull << 39 ||
       !q->AllocationBytes || q->AllocationBytes > UINT32_MAX ||
       q->AllocationBytes > (1ull << 39) - q->GpuVa || q->Write > 1 || q->Ready ||
       q->Reason || q->FailedVa)
      return REFUSED;
   const unsigned alloc = alloc_index((D3DKMT_HANDLE)q->Allocation);
   if (q->AllocationBytes > model.allocs[alloc].size)
      return REFUSED;
   q->AllocationBytes = model.allocs[alloc].size; /* always the whole of it */
   for (unsigned i = 0; i < model.proof_count && q->Reserved2; ++i)
      if (model.proofs[i].token == q->Reserved2 && model.proofs[i].alloc == alloc &&
          model.proofs[i].va == q->GpuVa && model.proofs[i].size == q->AllocationBytes &&
          model.proofs[i].write == (q->Write != 0)) {
         q->Ready = 1;
         return 0;
      }
   q->Reserved2 = 0;
   for (uint64_t o = 0; o < q->AllocationBytes; o += PAGE) {
      const unsigned p = page_at(q->GpuVa + o);
      q->FailedVa = q->GpuVa + o;
      if (p == ~0u || !model.pages[p].published || (q->Write && !model.pages[p].write)) {
         q->Reason = AppleAgxG3WalkLeafNotPublished;
         return 0;
      }
      if (model.pages[p].alloc != alloc || model.pages[p].offset != o) {
         q->Reason = APPLE_AGX_G3_NATIVE_QUERY_IDENTITY;
         return 0;
      }
   }
   q->Ready = 1;
   q->FailedVa = 0;
   q->Reserved2 = ++model.next_token;
   if (model.proof_count == 512) /* the driver forgets proofs too */
      model.proof_count = 0;
   model.proofs[model.proof_count].token = q->Reserved2;
   model.proofs[model.proof_count].va = q->GpuVa;
   model.proofs[model.proof_count].size = q->AllocationBytes;
   model.proofs[model.proof_count].alloc = alloc;
   model.proofs[model.proof_count++].write = q->Write != 0;
   return 0;
}

/* AdmissionGpuvaG3NativeQueryBatchEscape */
static NTSTATUS
native_query_batch(APPLE_AGX_G3_NATIVE_QUERY_BATCH *batch, unsigned size)
{
   if (size < sizeof(*batch) ||
       batch->Version != APPLE_AGX_G3_NATIVE_QUERY_BATCH_CACHED_VERSION || !batch->Count ||
       batch->Count > APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX ||
       batch->Bytes != sizeof(*batch) + batch->Count * sizeof(APPLE_AGX_G3_NATIVE_QUERY) ||
       batch->Bytes != size || batch->Ready || batch->FailedIndex || batch->Reserved[0] ||
       batch->Reserved[1])
      return REFUSED;
   APPLE_AGX_G3_NATIVE_QUERY *entries = (APPLE_AGX_G3_NATIVE_QUERY *)(batch + 1);
   unsigned hits = 0;
   for (unsigned i = 0; i < batch->Count; ++i) {
      const uint64_t token = entries[i].Reserved2;
      const NTSTATUS status = native_query(&entries[i]);
      if (status)
         return status;
      if (entries[i].Ready != 1) {
         batch->FailedIndex = i;
         return 0;
      }
      hits += token && token == entries[i].Reserved2;
   }
   batch->Reserved[0] = hits;
   batch->Reserved[1] = batch->Count - hits;
   batch->Ready = 1;
   return 0;
}

/* AdmissionGpuvaG4PreflightEscape */
static NTSTATUS
preflight_query(APPLE_AGX_G4_PREFLIGHT *q, unsigned size)
{
   static const APPLE_AGX_G4_FAILURE none;
   if (size != sizeof(*q) || q->Version != APPLE_AGX_G4_PREFLIGHT_VERSION ||
       q->Bytes != sizeof(*q) || !q->PrivateBytes || q->PrivateBytes > sizeof(q->Private) ||
       q->Ready || q->Status || q->ParseResult || memcmp(&q->Failure, &none, sizeof(none)))
      return REFUSED;
   if (q->PrivateBytes < sizeof(APPLE_AGX_G4_PRIVATE_HEADER)) {
      q->Status = (unsigned)REFUSED;
   } else if (AppleAgxG4IsCompute(q->Private, q->PrivateBytes)) {
      q->ParseResult = model_parse(q->Private, q->PrivateBytes, q->CommandVa, q->CommandBytes,
                                   &q->Failure);
      q->Status = q->ParseResult == AppleAgxG4ParseOk ? 0 : (unsigned)REFUSED;
   } else {
      APPLE_AGX_G4_SUBMIT_VIEW view;
      q->Status = render_check(q->Private, q->PrivateBytes, q->CommandVa, q->CommandBytes, &view,
                               &q->ParseResult, &q->Failure) ? 0 : (unsigned)REFUSED;
      model.render_refusals += q->Status != 0;
   }
   q->Ready = !q->Status;
   return 0;
}

static NTSTATUS APIENTRY
KernelEscape(const D3DKMT_ESCAPE *args)
{
   INJECT("Escape", false);
   CHECK(args->hAdapter == ADAPTER + 2 && args->hDevice == 0x200 && args->hContext == 0x500 &&
         model.contexts == 1 && args->Type == D3DKMT_ESCAPE_DRIVERPRIVATE &&
         !*(const UINT *)&args->Flags && args->PrivateDriverDataSize >= sizeof(UINT));
   const UINT magic = *(const UINT *)args->pPrivateDriverData;
   if (magic == APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC)
      return native_query_batch(args->pPrivateDriverData, args->PrivateDriverDataSize);
   if (magic == APPLE_AGX_G3_PRIVATE_MAGIC)
      return private_scene(args->pPrivateDriverData, args->PrivateDriverDataSize);
   CHECK(magic == APPLE_AGX_G4_PREFLIGHT_MAGIC); /* the other escapes are not ours */
   return preflight_query(args->pPrivateDriverData, args->PrivateDriverDataSize);
}

/* Windows returns before AdmissionDdiSubmitCommandVirtual sees the job, so a job
 * that the driver would refuse must never come here. */
static NTSTATUS APIENTRY
SubmitCommand(const D3DKMT_SUBMITCOMMAND *args)
{
   INJECT("SubmitCommand", false);
   CHECK(args->BroadcastContextCount == 1 && args->BroadcastContext[0] == 0x500 &&
         model.contexts == 1 && !*(const UINT *)&args->Flags && args->Commands &&
         args->CommandLength && !args->NumPrimaries && !args->NumHistoryBuffers &&
         !model.unsignalled && model.job_count < 128 &&
         model.state == D3DKMT_DEVICEEXECUTION_ACTIVE);
   struct job *job = &model.jobs[model.job_count];
   memset(job, 0, sizeof(*job));
   if (AppleAgxG4IsTouch(args->pPrivateDriverData, args->PrivateDriverDataSize)) {
      job->touch = true;
      ++model.touches;
   } else {
      APPLE_AGX_G4_FAILURE failure;
      job->size = args->PrivateDriverDataSize;
      CHECK(job->size <= sizeof(job->render));
      memcpy(&job->base, args->pPrivateDriverData, job->size);
      if (AppleAgxG4IsCompute(args->pPrivateDriverData, args->PrivateDriverDataSize)) {
         CHECK(args->PrivateDriverDataSize == sizeof(job->envelope));
         CHECK(model_parse(args->pPrivateDriverData, args->PrivateDriverDataSize, args->Commands,
                           args->CommandLength, &failure) == AppleAgxG4ParseOk);
         model.last = job->envelope;
      } else {
         APPLE_AGX_G4_SUBMIT_VIEW view;
         unsigned result;
         struct scene *scene =
            render_check(args->pPrivateDriverData, args->PrivateDriverDataSize, args->Commands,
                         args->CommandLength, &view, &result, &failure);
         CHECK(scene);
         render_build(&view);
         scene->queued = true;
         job->scene = scene->id;
         model.last_render = job->render;
         ++model.renders;
      }
      /* A shader may use any address: all of it is published. */
      for (unsigned p = 0; p < model.page_count; ++p)
         CHECK(model.pages[p].published);
      ++model.job_total;
      /* no two waiting jobs share a command or a preemption buffer */
      for (unsigned i = 0; i < model.job_count; ++i)
         CHECK(model.jobs[i].touch ||
               (model.jobs[i].base.CommandVa != job->base.CommandVa &&
                (model.jobs[i].scene || job->scene ||
                 model.jobs[i].envelope.Header.Preemption.Va !=
                    job->envelope.Header.Preemption.Va)));
   }
   for (unsigned p = 0; p < model.page_count; ++p)
      model.pages[p].published = true;
   ++model.job_count;
   model.unsignalled = true;
   return 0;
}

static NTSTATUS APIENTRY
SignalFromGpu2(const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *args)
{
   INJECT("SignalSynchronizationObjectFromGpu2", false);
   CHECK(args->ObjectCount == 1 && args->ObjectHandleArray[0] == 0x302 &&
         !*(const UINT *)&args->Flags && args->BroadcastContextCount == 1 &&
         args->BroadcastContextArray[0] == 0x500 &&
         args->MonitoredFenceValueArray[0] == model.signalled + 1);
   /* without a job only after a SubmitCommand that failed */
   CHECK(model.unsignalled || !strcmp(failed, "SubmitCommand"));
   ++model.signalled;
   if (model.unsignalled)
      model.jobs[model.job_count - 1].value = model.signalled;
   model.unsignalled = false;
   return 0;
}

static const struct agx_wddm_submit_thunks submit_thunks = {
   CreateContextVirtual, DestroyContext, KernelEscape, SubmitCommand, SignalFromGpu2};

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
   model.clusters = seed & 1;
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
            !model.fences && !model.contexts);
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
   if (!ref->timeline) {
      ref->count = 0; /* a new fence replaces the old one */
   } else if (ref->count && point <= ref->nodes[ref->count - 1].point) {
      /* DRM begins a new chain at the last point. Whoever waits for any point
       * up to there now waits for the old chain and the new fence. */
      point = ref->nodes[ref->count - 1].point;
      for (unsigned i = 0; i < ref->count; ++i)
         gpu = ref->nodes[i].gpu > gpu ? ref->nodes[i].gpu : gpu;
      ref->count = 0;
   }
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
      /* one in eight is not above the last point */
      const bool again = random_below(8) == 0 && reference_last(ref);
      const uint64_t next =
         !ref->timeline ? 0
         : again        ? 1 + random_below((uint32_t)reference_last(ref))
                        : reference_last(ref) + 1 + random_below(3);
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

/* Submission. Every buffer is mapped whole, as libasahi does it. */
#define BUFFERS 10u
#define UNIT    0x10000u

struct buffer {
   uint32_t handle, object, units;
   uint64_t va;
};

static int
bind_buffer(int fd, const struct buffer *b, uint64_t va, uint32_t flags)
{
   struct drm_asahi_gem_bind_op op = {.flags = flags, .handle = b->handle,
                                      .range = (uint64_t)b->units * UNIT, .addr = va};
   struct drm_asahi_vm_bind bind = {
      .vm_id = 1, .num_binds = 1, .stride = sizeof(op), .userptr = (uintptr_t)&op};
   return agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_BIND, &bind);
}

/* 0, or -1 when a call failed; then the buffer is not there. */
static int
make_buffer(int fd, struct buffer *b, unsigned slot, bool shadow)
{
   struct drm_asahi_gem_create create = {.size = (uint64_t)b->units * UNIT};
   if (agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_CREATE, &create))
      return -1;
   b->handle = create.handle;
   b->va = (128ull << 30) + slot * (1ull << 24);
   void *map = mmap(NULL, create.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                    (uint64_t)create.handle * PAGE);
   struct drm_asahi_gem_bind_object bind = {
      .op = DRM_ASAHI_BIND_OBJECT_OP_BIND, .handle = b->handle,
      .flags = DRM_ASAHI_BIND_OBJECT_USAGE_TIMESTAMPS, .range = create.size};
   /* An empty stream at both places where the tests start one */
   static const uint32_t stream[] = {0x60000168, 0x600fffff, 0x40000000, 0};
   if (map != MAP_FAILED) {
      memcpy(map, stream, sizeof(stream));
      memcpy((uint8_t *)map + 0x100, stream, sizeof(stream));
   }
   if (map != MAP_FAILED &&
       !bind_buffer(fd, b, b->va, DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE) &&
       (!shadow || !bind_buffer(fd, b, b->va + (64ull << 30), DRM_ASAHI_BIND_READ)) &&
       !agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_BIND_OBJECT, &bind)) {
      b->object = bind.object_handle;
      return 0;
   }
   struct drm_gem_close close = {.handle = b->handle};
   agx_win32_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close);
   b->handle = 0;
   return -1;
}

struct command {
   struct drm_asahi_cmd_header header;
   struct drm_asahi_cmd_compute compute;
};

static struct command
make_command(const struct buffer *stream)
{
   return (struct command){
      .header = {.cmd_type = DRM_ASAHI_CMD_COMPUTE, .size = sizeof(struct drm_asahi_cmd_compute),
                 .vdm_barrier = DRM_ASAHI_BARRIER_NONE},
      .compute = {.cdm_ctrl_stream_base = stream->va, .cdm_ctrl_stream_end = stream->va + 64}};
}

static int
send_bytes(int fd, const void *commands, uint32_t size, const struct drm_asahi_sync *syncs,
           uint32_t in, uint32_t out)
{
   struct drm_asahi_submit submit = {
      .syncs = (uintptr_t)syncs, .cmdbuf = (uintptr_t)commands, .queue_id = 1,
      .in_sync_count = in, .out_sync_count = out, .cmdbuf_size = size};
   return agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_SUBMIT, &submit);
}

static int
send_command(int fd, const struct command *command, const struct drm_asahi_sync *syncs,
             uint32_t in, uint32_t out)
{
   return send_bytes(fd, command, sizeof(*command), syncs, in, out);
}

/* What Honeykrisp sends for a render: the list of its attachments, where flags is
 * the size of a colour pixel (agx_win32_kernel.h), and the render. */
struct render_command {
   struct drm_asahi_cmd_header list_header;
   struct drm_asahi_attachment list[11];
   uint32_t count;
   struct drm_asahi_cmd_header header;
   struct drm_asahi_cmd_render render;
};

/* One colour target that fills the start of `target`. */
static struct render_command
make_render(const struct buffer *stream, const struct buffer *target, uint16_t width,
            uint16_t height, uint32_t pixel)
{
   return (struct render_command){
      .list_header = {.cmd_type = DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS,
                      .vdm_barrier = DRM_ASAHI_BARRIER_NONE,
                      .cdm_barrier = DRM_ASAHI_BARRIER_NONE},
      .list = {{.pointer = target->va, .size = (uint64_t)width * height * pixel, .flags = pixel}},
      .count = 1,
      .header = {.cmd_type = DRM_ASAHI_CMD_RENDER, .size = sizeof(struct drm_asahi_cmd_render),
                 .cdm_barrier = DRM_ASAHI_BARRIER_NONE},
      .render = {.vdm_ctrl_stream_base = stream->va, .isp_scissor_base = stream->va + 0x100,
                 .isp_dbias_base = stream->va + 0x200, .width_px = width, .height_px = height,
                 /* as asahi_fill_vdm_command, although there is no depth buffer */
                 .isp_zls_pixels = (width - 1u) | (height - 1u) << 15,
                 .layers = 1, .samples = 1, .utile_width_px = 32, .utile_height_px = 32,
                 .sample_size_B = pixel <= 8 ? 8 : 16}};
}

static uint32_t
render_bytes(const struct render_command *c, uint8_t bytes[1024])
{
   struct drm_asahi_cmd_header header = c->list_header;
   uint32_t size = 0;
   header.size = c->count * sizeof(c->list[0]);
   if (c->list_header.cmd_type == DRM_ASAHI_SET_FRAGMENT_ATTACHMENTS) {
      memcpy(bytes, &header, sizeof(header));
      memcpy(bytes + sizeof(header), c->list, header.size);
      size = sizeof(header) + header.size;
   }
   memcpy(bytes + size, &c->header, sizeof(c->header));
   memcpy(bytes + size + sizeof(c->header), &c->render, sizeof(c->render));
   return size + sizeof(c->header) + sizeof(c->render);
}

static int
send_render(int fd, const struct render_command *c, const struct drm_asahi_sync *syncs,
            uint32_t in, uint32_t out)
{
   uint8_t bytes[1024];
   const uint32_t size = render_bytes(c, bytes);
   return send_bytes(fd, bytes, size, syncs, in, out);
}

/* The last job is this render and differs only where it must. */
static void
check_render(const struct render_command *c, unsigned color_class, uint64_t timestamp)
{
   const struct render_envelope *e = &model.last_render;
   const bool zls = c->render.depth.base || c->render.stencil.base;
   APPLE_AGX_G4_NATIVE_HEADER header;
   APPLE_AGX_G4_NATIVE_RENDER got, want;
   CHECK(e->header.V2.Base.Version == APPLE_AGX_G4_PRIVATE_VERSION_PRIVATE_VA &&
         e->header.V2.Base.Reserved == color_class &&
         e->header.V2.Base.CommandBytes == 16 + c->count * 24 + sizeof(want));
   CHECK(e->native.list_header.Type == APPLE_AGX_G4_FRAGMENT_ATTACHMENTS &&
         e->native.list_header.Size == c->count * 24);
   for (uint32_t i = 0; i < c->count; ++i)
      CHECK(e->native.list[i].Pointer == c->list[i].pointer &&
            e->native.list[i].Size == c->list[i].size && !e->native.list[i].Pad &&
            !e->native.list[i].Flags);
   const uint8_t *render = (const uint8_t *)&e->native.list[c->count];
   memcpy(&header, render, sizeof(header));
   memcpy(&got, render + sizeof(header), sizeof(got));
   CHECK(header.Type == APPLE_AGX_G4_RENDER && header.Size == sizeof(want) &&
         !header.VdmBarrier && !header.CdmBarrier);
   memcpy(&want, &c->render, sizeof(want));
   want.Flags |= DRM_ASAHI_RENDER_NO_VERTEX_CLUSTERING;
   want.ZlsCtrl = zls ? want.ZlsCtrl : 0;
   want.IspZlsPixels = zls ? want.IspZlsPixels : 0;
   want.SamplerHeap = want.SamplerCount ? want.SamplerHeap : 0;
   memset(&want.TimestampsFragment, 0, sizeof(want.TimestampsFragment));
   if (timestamp)
      AppleAgxG4TimestampPublish(&want.TimestampsFragment, timestamp);
   CHECK(!memcmp(&got, &want, sizeof(want)));
}

/* Scenes that the kernel driver has not got back. */
static unsigned
scenes_held(void)
{
   unsigned held = 0;
   for (unsigned s = 0; s < 64; ++s)
      held += model.scenes[s].id && !model.scenes[s].released;
   return held;
}

static unsigned
submit_run(unsigned new_seed, unsigned new_fail_at, NTSTATUS status, bool renders)
{
   struct buffer buffers[BUFFERS] = {0};
   uint32_t timeline = 0, binary = 0;
   uint64_t point = 0;
   bool binary_set = false;

   begin(new_seed, new_fail_at, status);
   model.late = new_seed % 3 == 0;
   model.busy = new_seed % 2;
   model.finish_waits = true;
   int fd = open_queue();
   if (fd < 0)
      goto closed;
   CHECK(model.contexts == 1);
   struct util_sync_provider *provider = agx_win32_sync_provider(fd);
   CHECK(provider && !agx_win32_syncobj_create(fd, 0, &timeline) &&
         !agx_win32_syncobj_create(fd, 0, &binary));
   /* As hk_queue_init: point 1 is signalled, and the first job signals it again. */
   uint64_t one = 1;
   CHECK(!agx_win32_syncobj_timeline_signal(fd, &timeline, &one, 1));

   for (unsigned step = 0; step < 120 && !agx_win32_lost(fd); ++step) {
      struct buffer *b = &buffers[random_below(BUFFERS)];
      const unsigned kind = random_below(10);
      int result = 0;

      if (!b->handle) {
         b->units = 1 + random_below(3);
         result = make_buffer(fd, b, (unsigned)(b - buffers), random_below(2));
      } else if (kind == 0) {
         struct drm_gem_close close = {.handle = b->handle};
         result = agx_win32_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close);
         if (!result)
            b->handle = 0;
      } else if (kind == 1) {
         /* over its own mapping */
         result = bind_buffer(fd, b, b->va, DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE);
      } else if (kind == 2) {
         if ((uint64_t)model.fence < model.signalled)
            model_reach(model.fence + 1 +
                        random_below((uint32_t)(model.signalled - model.fence)));
      } else if (kind == 3) {
         uint64_t wanted = point ? 1 + random_below((uint32_t)point) : 0;
         if (point)
            result = agx_win32_syncobj_timeline_wait(fd, &timeline, &wanted, 1, INT64_MAX, 0,
                                                     NULL);
      } else {
         const struct buffer *other = &buffers[random_below(BUFFERS)];
         struct command command = make_command(b);
         const bool linked = random_below(3) == 0, samplers = random_below(3) == 0;
         const bool stamp = other->handle && random_below(2);
         struct drm_asahi_sync syncs[4];
         uint32_t in = 0;
         if (linked) { /* Honeykrisp does not know the length */
            command.compute.cdm_ctrl_stream_base = b->va + 0x100;
            command.compute.cdm_ctrl_stream_end = b->va + 0x100 + 65536;
         }
         if (samplers) {
            command.compute.sampler_heap = b->va;
            command.compute.sampler_count = 1024;
         }
         if (stamp) {
            command.compute.ts.end.handle = other->object;
            command.compute.ts.end.offset = 8 * random_below(16);
         }
         if (point)
            syncs[in++] = (struct drm_asahi_sync){DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ, timeline, point};
         if (binary_set)
            syncs[in++] = (struct drm_asahi_sync){DRM_ASAHI_SYNC_SYNCOBJ, binary, 0};
         syncs[in] = (struct drm_asahi_sync){DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ, timeline, point + 1};
         syncs[in + 1] = (struct drm_asahi_sync){DRM_ASAHI_SYNC_SYNCOBJ, binary, 0};
         const unsigned before = model.job_total;
         const bool render = renders && random_below(2);
         if (render) {
            static const uint16_t sizes[][2] = {{64, 64}, {33, 47}, {100, 60}, {512, 128}};
            static const uint8_t classes[] = {APPLE_AGX_G4_COLOR_1BYTE, APPLE_AGX_G4_COLOR_2BYTE,
                                              APPLE_AGX_G4_COLOR_BGRA8, APPLE_AGX_G4_COLOR_8BYTE,
                                              APPLE_AGX_G4_COLOR_16BYTE};
            const struct buffer *target = other->handle ? other : b;
            const uint16_t *size = sizes[random_below(4)];
            unsigned pixel = random_below(5), color_class;
            while (((uint64_t)size[0] * size[1] << pixel) > target->units * (uint64_t)UNIT)
               --pixel;
            color_class = classes[pixel];
            struct render_command r = make_render(b, target, size[0], size[1], 1u << pixel);
            const unsigned zls = random_below(4);
            if (random_below(2)) { /* the whole image, not only what is drawn */
               r.list[0].size = target->units * (uint64_t)UNIT;
            }
            if (zls == 1 || zls == 2) { /* with depth, or with nothing else */
               r.list[r.count] = (struct drm_asahi_attachment){b->va, UNIT, 0, 0};
               r.render.depth.base = b->va + 0x4000;
               r.render.depth.stride = 1;
               r.render.zls_ctrl = 0x80080;
               if (zls == 2) {
                  r.list[0] = r.list[1];
                  r.render.sample_size_B = 0;
                  color_class = APPLE_AGX_G4_COLOR_NONE;
               } else {
                  ++r.count;
               }
            }
            if (random_below(3) == 0)
               r.render.flags = DRM_ASAHI_RENDER_PROCESS_EMPTY_TILES;
            r.render.sampler_heap = b->va;
            r.render.sampler_count = samplers ? 1024 : 0;
            r.render.ts_frag.end = command.compute.ts.end;
            const unsigned before_renders = model.renders;
            result = send_render(fd, &r, syncs, in, 2);
            CHECK(result || model.renders == before_renders + 1);
            if (!result)
               check_render(&r, color_class,
                            stamp ? other->va + command.compute.ts.end.offset : 0);
         } else {
            result = send_command(fd, &command, syncs, in, 2);
         }
         if (result) {
            CHECK(model.job_total == before || agx_win32_lost(fd));
         } else if (render) {
            CHECK(model.job_total == before + 1);
            ++point;
            binary_set = true;
         } else {
            const APPLE_AGX_G4_COMPUTE_ENVELOPE *e = &model.last;
            const uint64_t end = b->va + (uint64_t)b->units * UNIT;
            const uint64_t asked = command.compute.cdm_ctrl_stream_end;
            uint64_t value;
            CHECK(model.job_total == before + 1);
            CHECK(!e->Native.VdmBarrier && !e->Native.CdmBarrier && !e->Header.Base.Reserved);
            CHECK(e->Compute.CdmCtrlStreamBase == command.compute.cdm_ctrl_stream_base &&
                  e->Compute.CdmCtrlStreamEnd == (asked < end ? asked : end));
            CHECK(e->Compute.SamplerHeap == (samplers ? b->va : 0) &&
                  e->Compute.SamplerCount == (samplers ? 1024u : 0u));
            CHECK(AppleAgxG4TimestampPublishVa(&e->Compute.Timestamps) ==
                  (stamp ? other->va + command.compute.ts.end.offset : 0));
            CHECK(e->Header.Preemption.Bytes == UNIT);
            ++point;
            binary_set = true;
            /* reached by the GPU, not by the call */
            CHECK(!provider->query(provider, &timeline, &value, 1, 0) && value < point);
         }
      }
      CHECK(!result || (fail_at && calls >= fail_at));
      /* A scene belongs to a job, or it was given back. */
      CHECK(scenes_held() <= AGX_WIN32_SLOTS || agx_win32_lost(fd));
   }
   if (agx_win32_lost(fd)) {
      const struct command command = {0};
      const unsigned before = model.job_total;
      CHECK(fail_at && send_command(fd, &command, NULL, 0, 0) == -1 && errno == EIO &&
            model.job_total == before);
   }
   provider->finalize(provider);
   agx_win32_close(fd);
closed:
   end();
   return calls;
}

/* The compute job that hung the GPU in EXP3322 (vkCmdCopyImageToBuffer), with
 * its addresses: 0 stream, 1 uniforms, 2 descriptors, 3 sampler, 4 pipeline and
 * code. The bytes of the preshader are those of the driver that ran. */
struct hung_job {
   struct agx_win32_binding items[5];
   uint8_t memory[5][0x4000];
   unsigned hidden; /* a bit per BO that the CPU never mapped */
   bool running; /* an earlier job may still write */
};

static const void *
hung_view(void *context, uint32_t bo)
{
   const struct hung_job *job = context;
   return job->hidden & 1u << (bo - 1) ? NULL : job->memory[bo - 1];
}

static int
inspect(struct hung_job *job)
{
   const struct agx_win32_vm vm = {job->items, 5, 5};
   const struct agx_win32_inspector by = {&vm, hung_view, job, !job->running};
   return agx_win32_inspect_compute(&by, job->items[1].va);
}

/* The programs of `job` for the load and store of the tiles, and the vertex
 * stream at 0x400 of the stream's BO. */
static int
inspect_draws(struct hung_job *job, struct drm_asahi_cmd_render *render)
{
   const struct agx_win32_vm vm = {job->items, 5, 5};
   const struct agx_win32_inspector by = {&vm, hung_view, job, !job->running};
   return agx_win32_inspect_render(&by, render);
}

static void
put(struct hung_job *job, unsigned bo, unsigned at, uint64_t value, unsigned bytes)
{
   memcpy(job->memory[bo] + at, &value, bytes);
}

static void
inspections(void)
{
   static const uint8_t preshader[] = {
      0x05, 0x01, 0xf0, 0x0d, 0x03, 0xc4, 0x72, 0x00, 0x38, 0x00,             /* load, wait */
      0xc5, 0x00, 0xe0, 0x3d, 0x01, 0x80, 0xf0, 0x00,                         /* mov du15, dr0 */
      0x2e, 0x01, 0x00, 0x00, 0x2c, 0x05, 0x00, 0x00,                         /* shl r0, r0, 5 */
      0xed, 0x00, 0x10, 0xc0, 0x00, 0x00, 0x00, 0x08,                         /* load ts0 */
      0x88, 0x00};
   enum { LOAD = 0x100 + 26, SHADER = 4, STREAM = 1 };
   static struct hung_job good, job;
   static const uint64_t bases[5] = {AGX_WIN32_USC_BASE + 0xfde80000, 0x2fffb10000, 0x2fffb20000,
                                     0x2fffb50000, 0x2ffff30000};
   for (unsigned i = 0; i < 5; ++i)
      good.items[i] = (struct agx_win32_binding){.va = bases[i], .size = 0x4000, .bo = i + 1};

   /* stream: barrier, launch 256x256x1 by 32x32x1, barrier, terminate */
   const uint32_t stream[] = {0x60000168, 1u << 1 | 1u << 4 | 1u << 9 | 1u << 12,
                              0xfde80300, 256, 256, 1, 32, 32, 1, 0x600fffff, 0x40000000, 0};
   memcpy(good.memory[1], stream, sizeof(stream));
   put(&good, 2, 0, 0x2fffb20000, 8);
   put(&good, 2, 8, 0x2fffb50c40, 8);
   put(&good, 0, 0x300, 0x1d | 8u << 20 | 0x2fffb20000ull >> 2 << 26, 8);
   put(&good, 0, 0x308, 0x9d | 1u << 20 | 0x2ffff30000ull >> 3 << 27, 8);
   put(&good, 0, 0x310, 0x4d, 4);
   put(&good, 0, 0x314, 0x0d | 3u << 10 | 0xfde80000ull << 16, 6);
   put(&good, 0, 0x31a, 0x8d | 3u << 8, 4);
   put(&good, 0, 0x31e, 0x38 | 0xc08000ull << 8 | 0xfde80100ull << 32, 8);
   memcpy(good.memory[0] + 0x100, preshader, sizeof(preshader));

   job = good;
   CHECK(inspect(&job) == EINVAL); /* the job that hung */
   job.running = true; /* behind its render, as it was */
   CHECK(inspect(&job) == EINVAL);
   put(&good, 0, LOAD + 7, 0x0c, 1); /* bit 58: the offset 48 is a constant */
   job = good;
   CHECK(!inspect(&job));
#define BAD(edit)                                                              \
   do {                                                                        \
      job = good;                                                              \
      edit;                                                                    \
      CHECK(inspect(&job) == EINVAL);                                          \
   } while (0)
   /* What the code itself says is wrong whatever memory holds. The rest is wrong
    * only when no earlier job can still write it. */
#define STALE(edit)                                                            \
   do {                                                                        \
      BAD(edit);                                                               \
      job.running = true;                                                      \
      CHECK(inspect(&job) == EAGAIN);                                          \
   } while (0)
#define ALWAYS(edit)                                                           \
   do {                                                                        \
      BAD(edit);                                                               \
      job.running = true;                                                      \
      CHECK(inspect(&job) == EINVAL);                                          \
   } while (0)
   ALWAYS(put(&job, 0, LOAD + 1, 8, 1));               /* ts8 of 8 */
   ALWAYS(put(&job, 0, LOAD + 7, 0x14, 1));            /* an unset uniform */
   ALWAYS((put(&job, 0, LOAD + 7, 0x10, 1), put(&job, 0, LOAD + 3, 0, 1))); /* the same, offset in r0 */
   STALE(put(&job, 2, 8, 0x2fffb53fc0, 8));            /* 24 bytes end above the mapping */
   STALE(put(&job, 2, 8, 0, 8));                       /* an empty descriptor set */
   STALE(put(&job, 0, 0x300, 0x1d | 8u << 20, 8));     /* uniforms at 0 */
   STALE(put(&job, 0, 0x308, 0x9d | 1u << 20, 8));     /* samplers at 0 */
   STALE(put(&job, 0, 0x316, 0xfdf80000, 4));          /* shader */
   STALE(put(&job, 0, 0x322, 0xfdf80000, 4));          /* preshader */
   STALE(put(&job, 0, 0x310, 0, 1));                   /* an unknown pipeline word */
   STALE(put(&job, 1, 8, 0xfdf80000, 4));              /* pipeline */
   STALE(put(&job, 1, 4, 3u << 27, 4));                /* mode 3 */
   STALE(put(&job, 1, 0, 0xa0000000, 4));              /* an unknown stream word */
   STALE(put(&job, 1, 0, 0x20000000, 8));              /* a link to 0 */
   STALE(put(&job, 1, 0, 0x2000002full | 0xffb10000ull << 32, 8)); /* a link to itself */
   STALE(job.items[1].size = 32);                      /* the launch is cut */
   /* An instruction that the disassembler does not know is no proof */
   job = good;
   put(&job, 0, LOAD + 8, 0, 2);
   CHECK(inspect(&job) == EAGAIN);
   /* Nor is memory that the CPU does not see: in turn code, stream, uniforms and,
    * which the check does not read, descriptors and samplers. */
   static const int unseen[5] = {EAGAIN, EAGAIN, EAGAIN, 0, 0};
   for (unsigned i = 0; i < 5; ++i) {
      job = good;
      job.hidden = 1u << i;
      CHECK(inspect(&job) == unseen[i]);
   }
   /* The first launch may write what the second one reads */
   job = good;
   memcpy(job.memory[1] + 4 + 32, stream + 1, 4 * 8);
   put(&job, 1, 4 + 64, 0x40000000, 8);
   CHECK(!inspect(&job));
   put(&job, 1, 4 + 32 + 4, 0xfdf80000, 4);
   CHECK(inspect(&job) == EAGAIN);
   memcpy(job.memory[0] + 0x800, job.memory[0], 0x400);
   put(&job, 0, 0x800 + LOAD + 7, 0x08, 1);
   put(&job, 0, 0x800 + 0x31e, 0x38 | 0xc08000ull << 8 | 0xfde80900ull << 32, 8);
   put(&job, 1, 4 + 32 + 4, 0xfde80b00, 4);
   CHECK(inspect(&job) == EINVAL); /* but not the code: r24 again */
#undef BAD
#undef STALE
#undef ALWAYS
   /* an offset in a declared register: only the GPU knows it */
   job = good;
   put(&job, 0, LOAD, 0x1000ed, 4);
   put(&job, 0, LOAD + 3, 0, 1);
   put(&job, 0, LOAD + 7, 0x08, 1);
   CHECK(!inspect(&job));
   /* sizes that the GPU reads from a buffer: from a mapped one only */
   const uint32_t indirect[] = {stream[0], stream[1] | 1u << 27, stream[2], 0x2f, 0xffb20000,
                                32, 32, 1, stream[9], stream[10], 0};
   job = good;
   memcpy(job.memory[1], indirect, sizeof(indirect));
   CHECK(!inspect(&job));
   put(&job, 1, 16, 0xffb23ff8, 4);
   CHECK(inspect(&job) == EINVAL);
   /* a stream that the GPU writes and that returns is not read, what follows is */
   job = good;
   const uint32_t call[] = {0x30000000, 0, 0x40000000, 0};
   memcpy(job.memory[1], call, sizeof(call));
   CHECK(inspect(&job) == EAGAIN);
   put(&job, 1, 8, 0xa0000000, 4);
   CHECK(inspect(&job) == EAGAIN);
   /* a link to a second stream */
   job = good;
   memcpy(job.memory[1] + 0x200, stream, sizeof(stream));
   put(&job, 1, 0, 0x2000002full | 0xffb10200ull << 32, 8);
   CHECK(!inspect(&job));

   /* Renders with the same programs. The vertex stream: barrier, state (restart
    * index, both shader words, "unknown": 5 words and one of padding),
    * a state record, an indexed draw, an indirect one, terminate. The record: one
    * viewport, output select, both varying counts, cull, the fragment shader,
    * output size. */
   const uint32_t vdm[] = {
      0x20000008,
      0x40000027, ~0u, 1u << 1 | 1u << 4 | 1u << 9 | 1u << 12, 0xfde80300, 1, 0,
      0x0000002f | 23u << 8, 0xffb10800,
      0x61f2062f, 0xffb20100, 3, 1, 0, 64,
      0x6400062f, 0x2f, 0xffb20200,
      0xc0000000};
   uint32_t record[23] = {1u << 8 | 1u << 11 | 1u << 17 | 1u << 18 | 1u << 19 | 1u << 21 |
                          1u << 23 | 1u << 27};
   record[1 + 1 + 7 + 4 + 0] = 1u << 1 | 1u << 4 | 1u << 9 | 1u << 12 | 2u << 16;
   record[1 + 1 + 7 + 4 + 1] = 0xfde80300;
   record[1 + 1 + 7 + 4 + 2] = 0xfde80400;
   enum { VDM = 0x400, VERTEX = VDM + 16, RECORD = 0x800, FRAGMENT = RECORD + 4 * 13 + 4 };
   const uint32_t counts = vdm[3];
   const struct drm_asahi_cmd_render sound = {
      .vdm_ctrl_stream_base = bases[1] + VDM, .bg = {0xfde80304, counts},
      .eot = {0xfde80304, counts}, .partial_bg = {0xfde80304, counts},
      .partial_eot = {0xfde80304, counts}};
   struct drm_asahi_cmd_render render = sound;
   const uint32_t record_words = 1 + 1 + 7 + 4 + 4 + 1;
   memcpy(good.memory[1] + VDM, vdm, sizeof(vdm));
   put(&good, 1, VDM + 28, 0x2f | record_words << 8, 4);
   memcpy(good.memory[1] + RECORD, record, 4 * record_words);
   /* a second set of programs, with the preshader that hung, for one user at a time */
   memcpy(good.memory[0] + 0x800, good.memory[0], 0x400);
   put(&good, 0, 0x800 + LOAD + 7, 0x08, 1);
   put(&good, 0, 0x800 + 0x31e, 0x38 | 0xc08000ull << 8 | 0xfde80900ull << 32, 8);
#define DRAWS(result, settled, edit)                                           \
   do {                                                                        \
      job = good;                                                              \
      render = sound;                                                          \
      edit;                                                                    \
      CHECK(inspect_draws(&job, &render) == (settled));                        \
      job.running = true;                                                      \
      CHECK(inspect_draws(&job, &render) == (result));                         \
   } while (0)
   DRAWS(0, 0, (void)0);
   DRAWS(EINVAL, EINVAL, put(&job, 1, VERTEX, 0xfde80b00, 4));
   DRAWS(EINVAL, EINVAL, put(&job, 1, FRAGMENT, 0xfde80b00, 4));
   DRAWS(EINVAL, EINVAL, render.bg.usc = 0xfde80b04);
   DRAWS(EINVAL, EINVAL, render.eot.usc = 0xfde80b04);
   DRAWS(EINVAL, EINVAL, render.partial_bg.usc = 0xfde80b04);
   DRAWS(EINVAL, EINVAL, render.partial_eot.usc = 0xfde80b04);
   DRAWS(EINVAL, EINVAL, (put(&job, 0, LOAD + 1, 8, 1), put(&job, 1, VERTEX - 4, 2u << 4 | 1u << 12, 4),
                          put(&job, 1, FRAGMENT - 4, 2u << 4 | 1u << 12, 4),
                          render.bg.rsrc_spec = render.eot.rsrc_spec = render.partial_bg.rsrc_spec =
                             2u << 4 | 1u << 12)); /* ts8: too many for the last program alone */
   DRAWS(0, 0, render.partial_eot.usc = 0);
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM, 0xe0000000, 4));          /* an unknown block */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM, 0x28000000, 4));          /* a return */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM + 4, 0x40000067, 4));      /* an unknown state */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VERTEX, 0xfdf80000, 4));
   DRAWS(EAGAIN, EINVAL, put(&job, 1, FRAGMENT, 0xfdf80000, 4));
   DRAWS(EAGAIN, EINVAL, put(&job, 1, FRAGMENT + 4, 0xfdf80000, 4)); /* coefficients */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM + 32, 0xfff80000, 4));     /* the record */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM + 29, record_words + 1, 1)); /* its size */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, RECORD, record[0] | 1u << 9, 4));
   DRAWS(EAGAIN, EAGAIN, put(&job, 1, VDM + 29, 0, 1));
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM + 40, 0xfff80000, 4));     /* indices */
   DRAWS(0, 0, (put(&job, 1, VDM + 40, 0xfff80000, 4), put(&job, 1, VDM + 56, 0, 4))); /* none */
   DRAWS(EAGAIN, EINVAL, put(&job, 1, VDM + 68, 0xffb23ff8, 4));     /* sizes of a draw */
   DRAWS(EAGAIN, EINVAL, render.vdm_ctrl_stream_base = bases[1] + 0x3ffc);
   DRAWS(EAGAIN, EAGAIN, put(&job, 1, VDM + 36, 0xa0000000, 4));     /* tessellation */
   DRAWS(EAGAIN, EAGAIN, put(&job, 1, VDM + 36, 0x62000000, 4));     /* unknown draw words */
   DRAWS(EAGAIN, EAGAIN, put(&job, 1, VDM + 36, 0x90000000, 8));     /* a call */
   DRAWS(EAGAIN, EAGAIN, job.hidden = 1u << 0);
   DRAWS(EAGAIN, EAGAIN, job.hidden = 1u << 1);
   DRAWS(EAGAIN, EAGAIN, job.hidden = 1u << 2);
   /* a link to a second stream, whose vertex shader keeps the counts */
   DRAWS(EINVAL, EINVAL, (put(&job, 1, VDM + 28, 0x8000002full | 0xffb10700ull << 32, 8),
                          put(&job, 1, 0x700, 0x40000004ull | 0xfde80b00ull << 32, 8),
                          put(&job, 1, 0x708, 0xc0000000, 4)));
#undef DRAWS
}

/* Jobs that must be refused before Windows sees them. */
static void
submit_refusals(void)
{
   struct buffer a = {.units = 1}, b = {.units = 2};
   struct drm_asahi_sync sync = {DRM_ASAHI_SYNC_TIMELINE_SYNCOBJ, 0, 5};
   const uint64_t code = AGX_WIN32_USC_BASE + AGX_WIN32_USC_FIRST;
   uint64_t five = 5;

   begin(1, 0, 0);
   model.finish_waits = true;
   int fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, false));
   CHECK(!agx_win32_syncobj_create(fd, 0, &sync.handle));
#define REFUSE(edit, error)                                                    \
   do {                                                                        \
      struct command c = make_command(&a);                                     \
      edit;                                                                    \
      CHECK(send_command(fd, &c, NULL, 0, 0) == -1 && errno == (error) &&      \
            !model.job_total && !agx_win32_lost(fd));                          \
   } while (0)
   REFUSE(c.header.cmd_type = DRM_ASAHI_CMD_RENDER, EOPNOTSUPP);
   REFUSE(c.header.size += 8, EINVAL);
   REFUSE(c.header.cdm_barrier = 1, EINVAL);
   REFUSE(c.compute.flags = 1, EINVAL);
   REFUSE(c.compute.ts.start.handle = 1, EINVAL);
   REFUSE(c.compute.ts.end.handle = 7, EINVAL);
   REFUSE((c.compute.ts.end.handle = a.object, c.compute.ts.end.offset = UNIT), EINVAL);
   REFUSE((c.compute.ts.end.handle = a.object, c.compute.ts.end.offset = 4), EINVAL);
   REFUSE(c.compute.cdm_ctrl_stream_base = 0, EINVAL);
   REFUSE(c.compute.cdm_ctrl_stream_base = a.va + UNIT, EINVAL);
   REFUSE(c.compute.cdm_ctrl_stream_base += 2, EINVAL);
   REFUSE(c.compute.cdm_ctrl_stream_end = a.va, EINVAL);
   /* only the parser of the kernel driver finds these */
   REFUSE((c.compute.sampler_heap = a.va, c.compute.sampler_count = 1025), EINVAL);
   REFUSE((c.compute.sampler_heap = a.va + UNIT - 16, c.compute.sampler_count = 2), EINVAL);
   REFUSE(c.compute.helper.binary = AGX_WIN32_USC_FIRST | 1, EINVAL);
   REFUSE((c.compute.helper.binary = AGX_WIN32_USC_FIRST | 1, c.compute.helper.data = a.va),
          EINVAL);

   const struct command good = make_command(&a);
   struct drm_asahi_submit submit = {
      .cmdbuf = (uintptr_t)&good, .queue_id = 2, .cmdbuf_size = sizeof(good)};
   CHECK(agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_SUBMIT, &submit) == -1 && errno == EINVAL);
   submit.queue_id = 1;
   submit.cmdbuf_size = 8;
   CHECK(agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_SUBMIT, &submit) == -1 && errno == EINVAL);
   /* waits for a point nobody signals; signals an object that does not exist */
   CHECK(send_command(fd, &good, &sync, 1, 0) == -1 && errno == EINVAL);
   struct drm_asahi_sync nobody = sync;
   nobody.handle = 99;
   CHECK(send_command(fd, &good, &nobody, 0, 1) == -1 && errno == EINVAL && !model.job_total);
   /* signals a point already passed: it is open again until the job is done */
   CHECK(!agx_win32_syncobj_timeline_signal(fd, &sync.handle, &five, 1));
   CHECK(!send_command(fd, &good, &sync, 0, 1) && model.job_total == 1);
   model.finish_waits = false;
   CHECK(agx_win32_syncobj_timeline_wait(fd, &sync.handle, &five, 1, 0, 0, NULL) == -1 &&
         errno == ETIME);
   model.finish_waits = true;
   CHECK(!agx_win32_syncobj_timeline_wait(fd, &sync.handle, &five, 1, INT64_MAX, 0, NULL));
   CHECK(!send_command(fd, &good, &sync, 1, 0) && model.job_total == 2);

   /* more jobs than slots, none finished before somebody waits for it */
   for (unsigned i = 0; i < 100; ++i)
      CHECK(!send_command(fd, &good, NULL, 0, 0) && model.job_count <= AGX_WIN32_SLOTS);
   CHECK(model.job_count == AGX_WIN32_SLOTS);
   model.job_total = 1;

   /* a helper program that is mapped */
   struct command helper = good;
   helper.compute.helper.binary = AGX_WIN32_USC_FIRST | 1;
   helper.compute.helper.cfg = 3u << 16;
   helper.compute.helper.data = a.va + 64;
   CHECK(!bind_buffer(fd, &a, code, DRM_ASAHI_BIND_READ));
   CHECK(!send_command(fd, &helper, NULL, 0, 0) && model.job_total == 2 &&
         !memcmp(&model.last.Compute.Helper, &helper.compute.helper,
                 sizeof(helper.compute.helper)));

   /* a buffer mapped in part cannot be proven */
   struct drm_asahi_gem_bind_op op = {
      .flags = DRM_ASAHI_BIND_UNBIND, .range = PAGE, .addr = b.va};
   struct drm_asahi_vm_bind bind = {
      .vm_id = 1, .num_binds = 1, .stride = sizeof(op), .userptr = (uintptr_t)&op};
   CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_VM_BIND, &bind));
   CHECK(send_command(fd, &good, NULL, 0, 0) == -1 && errno == EINVAL && model.job_total == 2);
   CHECK(!bind_buffer(fd, &b, b.va, DRM_ASAHI_BIND_READ));
   CHECK(!send_command(fd, &good, NULL, 0, 0) && model.job_total == 3);

   /* The driver sees another owner: no empty job can help. */
   const unsigned p = page_at(b.va), owner = model.pages[p].alloc;
   model.pages[p].alloc = 0;
   model.proof_count = 0;
   CHECK(send_command(fd, &good, NULL, 0, 0) == -1 && errno == ENOMEM &&
         model.job_total == 3 && !model.touches);
   /* Not published yet: one empty job, then the real one. */
   model.pages[p].alloc = owner;
   model.pages[p].published = false;
   CHECK(!send_command(fd, &good, NULL, 0, 0) && model.job_total == 4 && model.touches == 1);
   agx_win32_close(fd);
   end();

   /* judged but not sent */
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "check");
   begin(2, 0, 0);
   fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true));
   CHECK(send_command(fd, &good, NULL, 0, 0) == -1 && errno == ENODEV && !model.job_total &&
         model.proof_count == 3 && !agx_win32_lost(fd));
   agx_win32_close(fd);
   end();

   /* no switch, or another word: no context and no job */
   static const char *const words[] = {NULL, "", "1", "COMPUTE", "computes", "stub"};
   for (unsigned i = 0; i < 6; ++i) {
      SetEnvironmentVariableA("AGX_VK_SUBMIT", words[i]);
      begin(3, 0, 0);
      fd = open_queue();
      CHECK(fd >= 0 && !model.contexts && !make_buffer(fd, &a, 0, true));
      CHECK(send_command(fd, &good, NULL, 0, 0) == -1 && errno == ENODEV && !model.job_total &&
            !model.touches);
      agx_win32_close(fd);
      end();
   }
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "compute");

   /* The job hangs, or faults, and then its buffer is closed: it stays. */
   for (unsigned i = 0; i < 2; ++i) {
      begin(4 + i, 0, 0);
      fd = open_queue();
      CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) &&
            !send_command(fd, &good, NULL, 0, 0));
      if (i)
         model_reach(UINT64_MAX);
      model.state = i ? D3DKMT_DEVICEEXECUTION_ERROR_DMAPAGEFAULT
                      : D3DKMT_DEVICEEXECUTION_HUNG;
      const unsigned pages = model.page_count;
      struct drm_gem_close close = {.handle = a.handle};
      CHECK(agx_win32_ioctl(fd, DRM_IOCTL_GEM_CLOSE, &close) == -1 && errno == EIO);
      CHECK(agx_win32_lost(fd) && pages == model.page_count);
      agx_win32_close(fd);
      end();
   }
}

/* AGX_VK_INSPECT: what is wrong is refused, what cannot be judged goes on. */
static void
inspected_jobs(void)
{
   struct buffer a = {.units = 1}, b = {.units = 5};
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "render");
   for (unsigned on = 0; on < 2; ++on) {
      SetEnvironmentVariableA("AGX_VK_INSPECT", on ? "1" : NULL);
      begin(1, 0, 0);
      model.finish_waits = true;
      int fd = open_queue();
      CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, true));
      /* zeros are neither a launch nor a state record */
      struct command job = make_command(&a);
      job.compute.cdm_ctrl_stream_base = a.va + UNIT - 4;
      job.compute.cdm_ctrl_stream_end = a.va + UNIT;
      struct render_command render = make_render(&a, &b, 64, 64, 4);
      render.render.vdm_ctrl_stream_base = a.va + UNIT - 4;
      const int result = on ? -1 : 0;
      CHECK(send_command(fd, &job, NULL, 0, 0) == result && (!on || errno == EINVAL));
      model_reach(model.signalled);
      CHECK(send_render(fd, &render, NULL, 0, 0) == result && (!on || errno == EINVAL));
      CHECK(model.job_total == (on ? 0 : 2) && !agx_win32_lost(fd));
      model_reach(model.signalled);
      const struct command good = make_command(&a);
      CHECK(!send_command(fd, &good, NULL, 0, 0));
      /* that one still runs and may write the streams */
      const unsigned before = model.job_total;
      CHECK(!send_command(fd, &job, NULL, 0, 0) && !send_render(fd, &render, NULL, 0, 0) &&
            model.job_total == before + 2);
      model_reach(model.signalled);
      CHECK(send_command(fd, &job, NULL, 0, 0) == result);
      /* a stream that the CPU never saw */
      struct drm_asahi_gem_create create = {.size = UNIT};
      CHECK(!agx_win32_ioctl(fd, DRM_IOCTL_ASAHI_GEM_CREATE, &create));
      const struct buffer unseen = {.units = 1, .handle = create.handle,
                                    .va = (128ull << 30) + (2ull << 24)};
      CHECK(!bind_buffer(fd, &unseen, unseen.va, DRM_ASAHI_BIND_READ | DRM_ASAHI_BIND_WRITE));
      const struct command dark = make_command(&unseen);
      model_reach(model.signalled);
      CHECK(!send_command(fd, &dark, NULL, 0, 0));
      agx_win32_close(fd);
      end();
   }
   SetEnvironmentVariableA("AGX_VK_INSPECT", NULL);
}

/* Renders that must be refused before Windows sees them; none keeps its scene. */
static void
render_refusals(void)
{
   struct buffer a = {.units = 1}, b = {.units = 5}, c = {.units = 1};
   const uint64_t code = AGX_WIN32_USC_BASE + AGX_WIN32_USC_FIRST;

   SetEnvironmentVariableA("AGX_VK_SUBMIT", "render");
   begin(1, 0, 0);
   model.finish_waits = true;
   int fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, true) &&
         !make_buffer(fd, &c, 2, false));
   CHECK(!bind_buffer(fd, &c, code, DRM_ASAHI_BIND_READ));
   bool borrows = false; /* a scene, before the refusal */
#define REFUSE_RENDER(edit, error)                                             \
   do {                                                                        \
      struct render_command r = make_render(&a, &b, 64, 64, 4);                \
      const unsigned before = model.acquired;                                  \
      edit;                                                                    \
      CHECK(send_render(fd, &r, NULL, 0, 0) == -1);                            \
      CHECK(errno == (error));                                                 \
      CHECK(!model.job_total && !agx_win32_lost(fd) && !scenes_held());        \
      CHECK(!model.render_refusals);                                           \
      CHECK(borrows || model.acquired == before);                              \
   } while (0)
   REFUSE_RENDER(r.render.layers = 2, EOPNOTSUPP);
   REFUSE_RENDER(r.render.layers = 0, EINVAL);
   REFUSE_RENDER(r.header.size += 8, EINVAL);
   REFUSE_RENDER(r.header.vdm_barrier = 1, EINVAL);
   REFUSE_RENDER(r.header.cmd_type = 9, EINVAL);
   REFUSE_RENDER(r.list_header.cmd_type = 0, EINVAL); /* no list */
   REFUSE_RENDER(r.count = 0, EINVAL);
   REFUSE_RENDER((r.count = 11), EINVAL);
   REFUSE_RENDER(r.list[0].flags = 3, EINVAL);
   REFUSE_RENDER(r.list[0].flags = 32, EINVAL);
   REFUSE_RENDER(r.list[0].pad = 1, EINVAL);
   REFUSE_RENDER(r.render.ts_vtx.end.handle = a.object, EINVAL);
   REFUSE_RENDER(r.render.ts_vtx.start.handle = a.object, EINVAL);
   REFUSE_RENDER(r.render.ts_frag.start.handle = a.object, EINVAL);
   REFUSE_RENDER(r.render.ts_frag.end.handle = 7, EINVAL);
   REFUSE_RENDER(r.render.width_px = 0, EINVAL);
   REFUSE_RENDER(r.render.width_px = 16385, EINVAL);
   REFUSE_RENDER(r.render.utile_width_px = 64, EINVAL);
   REFUSE_RENDER(r.render.samples = 3, EINVAL);
   /* these need a kernel driver that takes them */
   REFUSE_RENDER((r.render.depth.base = a.va, r.render.isp_zls_pixels = 0), EOPNOTSUPP);
   REFUSE_RENDER((r.render.stencil.base = a.va, r.render.isp_zls_pixels += 1 << 15), EOPNOTSUPP);
   REFUSE_RENDER((r.list[0].flags = 0, r.render.stencil.base = b.va), EOPNOTSUPP);
   /* only the parser of the kernel driver finds these */
   borrows = true;
   REFUSE_RENDER(r.render.flags = 8, EINVAL);
   REFUSE_RENDER(r.list[0].size = 6 * UNIT, EINVAL);
   REFUSE_RENDER(r.list[0].pointer += 64ull << 30, EINVAL); /* read-only */
   REFUSE_RENDER(r.list[0].pointer = APPLE_AGX_G4_PRIVATE_VA_BASE + 0x100000, EINVAL);
   REFUSE_RENDER((r.list[1] = (struct drm_asahi_attachment){a.va, 2 * UNIT, 0, 0}, r.count = 2),
                 EINVAL);
   REFUSE_RENDER(r.render.vdm_ctrl_stream_base = 0, EINVAL);
   REFUSE_RENDER(r.render.vdm_ctrl_stream_base = a.va + UNIT, EINVAL);
   REFUSE_RENDER(r.render.isp_scissor_base = a.va + UNIT, EINVAL);
   REFUSE_RENDER(r.render.isp_oclqry_base = b.va + 2 * UNIT, EINVAL); /* needs 256 KiB */
   REFUSE_RENDER(r.render.isp_oclqry_base = b.va + (64ull << 30), EINVAL);
   REFUSE_RENDER(r.render.bg.usc = 4 | 0x40000, EINVAL);
   REFUSE_RENDER((r.render.depth.base = a.va + UNIT), EINVAL);
   /* and only its builder these */
   REFUSE_RENDER(r.render.isp_dbias_base = 0, EINVAL);
   REFUSE_RENDER(r.render.isp_scissor_base = 0, EINVAL);
   REFUSE_RENDER(r.list[0].size = 64 * 64 * 4 - 1, EINVAL);
   REFUSE_RENDER((r.render.samples = 4, r.render.utile_width_px = r.render.utile_height_px = 16),
                 EINVAL); /* the target has one sample */
   REFUSE_RENDER(r.render.sample_size_B = 0, EINVAL);
   REFUSE_RENDER(r.render.sample_size_B = 12, EINVAL);
   REFUSE_RENDER(r.render.sample_size_B = 40, EINVAL); /* above the tile memory */
   REFUSE_RENDER(r.render.flags = DRM_ASAHI_RENDER_VERTEX_SCRATCH, EINVAL);
   REFUSE_RENDER((r.list[0].flags = 0, r.render.depth.base = a.va), EINVAL);
   CHECK(!model.renders && model.acquired > 10);

   /* four targets, depth and stencil, programs, occlusion queries */
   struct render_command r = make_render(&a, &b, 64, 64, 4);
   for (r.count = 1; r.count < 4; ++r.count)
      r.list[r.count] = (struct drm_asahi_attachment){b.va + r.count * UNIT, 64 * 64 * 8, 0, 8};
   r.list[r.count++] = (struct drm_asahi_attachment){a.va, UNIT, 0, 0};
   r.list[r.count++] = (struct drm_asahi_attachment){a.va, UNIT, 0, 0};
   r.render.sample_size_B = 32;
   r.render.utile_height_px = 16;
   r.render.depth.base = a.va;
   r.render.stencil.base = a.va + PAGE;
   r.render.isp_oclqry_base = b.va;
   r.render.bg.usc = r.render.eot.usc = r.render.partial_bg.usc = r.render.partial_eot.usc =
      (uint32_t)AGX_WIN32_USC_FIRST | 4;
   r.render.flags = DRM_ASAHI_RENDER_VERTEX_SCRATCH;
   r.render.vertex_helper.binary = (uint32_t)AGX_WIN32_USC_FIRST | 1;
   r.render.vertex_helper.data = a.va + 64;
   CHECK(!send_render(fd, &r, NULL, 0, 0) && model.renders == 1);
   check_render(&r, APPLE_AGX_G4_COLOR_BGRA8, 0);
   /* no target at all: a page takes the place; and a large size */
   r = make_render(&a, &c, 8192, 8192, 0);
   r.list[0].size = PAGE;
   r.render.sample_size_B = 0;
   CHECK(!send_render(fd, &r, NULL, 0, 0) && model.renders == 2);
   check_render(&r, APPLE_AGX_G4_COLOR_NONE, 0);

   /* Small utiles: the scene has the size for the clusters of the GPU. */
   r = make_render(&a, &b, 128, 128, 4);
   r.list[0].size *= 4;
   r.render.samples = 4;
   r.render.utile_width_px = r.render.utile_height_px = 16;
   CHECK(!send_render(fd, &r, NULL, 0, 0) && model.renders == 3);
   check_render(&r, APPLE_AGX_G4_COLOR_BGRA8, 0);
   CHECK(model.last_render.header.V2.Process[3].Bytes == 0x10000 && model.clusters == 1);

   /* More renders than the kernel driver has scenes for, none finished before
    * somebody waits for it. */
   for (unsigned i = 0; i < 100; ++i) {
      r = make_render(&a, &b, 64, (uint16_t)(64 + 32 * (i % 3)), 4);
      CHECK(!send_render(fd, &r, NULL, 0, 0) && model.job_count <= AGX_WIN32_SLOTS);
   }
   CHECK(model.renders == 103 && model.refused_scenes);
   /* Finished jobs give their scenes back with the next job of any kind. */
   model_reach(model.signalled);
   const struct command compute = make_command(&a);
   CHECK(!send_command(fd, &compute, NULL, 0, 0) && !scenes_held());
   agx_win32_close(fd);
   end();

   /* A kernel driver that takes other depth sizes and stencil alone. */
   begin(1, 0, 0);
   model.finish_waits = true;
   model.info.Features |= AGX_WIN32_DEVICE_FEATURE_FREE_DEPTH;
   fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, true));
   REFUSE_RENDER((r.list[0].flags = 0, r.render.stencil.base = a.va), EINVAL);
   REFUSE_RENDER((r.render.depth.base = a.va, r.render.isp_zls_pixels = 1u << 30), EINVAL);
   r = make_render(&a, &b, 64, 64, 4);
   r.list[r.count++] = (struct drm_asahi_attachment){a.va, UNIT, 0, 0};
   r.render.depth.base = a.va;
   r.render.isp_zls_pixels = 149 | 89 << 15;
   CHECK(!send_render(fd, &r, NULL, 0, 0) && model.renders == 1);
   check_render(&r, APPLE_AGX_G4_COLOR_BGRA8, 0);
   r = make_render(&a, &b, 64, 64, 4);
   r.list[0].flags = 0;
   r.render.sample_size_B = 0;
   r.render.stencil.base = b.va + PAGE / 2;
   CHECK(!send_render(fd, &r, NULL, 0, 0) && model.renders == 2);
   check_render(&r, APPLE_AGX_G4_COLOR_NONE, 0);
   agx_win32_close(fd);
   end();

   /* judged but not sent */
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "check");
   begin(2, 0, 0);
   fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, true));
   r = make_render(&a, &b, 64, 64, 4);
   CHECK(send_render(fd, &r, NULL, 0, 0) == -1 && errno == ENODEV && !model.job_total &&
         model.acquired == 1 && !scenes_held() && !agx_win32_lost(fd));
   agx_win32_close(fd);
   end();

   /* the switch of the compute step does not let renders through */
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "compute");
   begin(3, 0, 0);
   fd = open_queue();
   CHECK(fd >= 0 && !make_buffer(fd, &a, 0, true) && !make_buffer(fd, &b, 1, true));
   CHECK(send_render(fd, &r, NULL, 0, 0) == -1 && errno == EOPNOTSUPP && !model.acquired &&
         !model.job_total);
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
      case 3: model.info.Features = 0x100; break;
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
   SetEnvironmentVariableA("AGX_VK_SUBMIT", NULL);
   agx_wddm_set_thunks(&thunks, &submit_thunks);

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
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "compute");
   inspections();
   inspected_jobs();
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "compute");
   SetEnvironmentVariableA("AGX_VK_INSPECT", "1");
   submit_refusals();
   printf("refused jobs: none reaches Windows\n");
   unsigned jobs = 0, touches = 0, most = 0;
   total = 0;
   for (unsigned s = 1; s <= 600; ++s) {
      total += submit_run(s, 0, 0, false);
      jobs += model.job_total;
      touches += model.touches;
      most = model.job_total > most ? model.job_total : most;
   }
   printf("600 series of submissions, %u calls, %u jobs (up to %u), %u empty jobs: accepted\n",
          total, jobs, most, touches);
   total = 0;
   for (unsigned s = 1; s <= 9; ++s) {
      const unsigned count = submit_run(s, 0, 0, false);
      for (unsigned n = 1; n <= count; ++n, total += 2) {
         submit_run(s, n, REFUSED, false);
         submit_run(s, n, NO_MEMORY_, false);
      }
   }
   printf("%u single failures of submissions: ok\n", total);

   SetEnvironmentVariableA("AGX_VK_INSPECT", NULL);
   render_refusals();
   printf("refused renders: none reaches Windows, none keeps a scene\n");
   SetEnvironmentVariableA("AGX_VK_SUBMIT", "render");
   unsigned renders = 0, waits = 0;
   total = jobs = 0;
   for (unsigned s = 1; s <= 200; ++s) {
      total += submit_run(s, 0, 0, true);
      jobs += model.job_total;
      renders += model.renders;
      waits += model.refused_scenes;
   }
   printf("200 series with renders, %u calls, %u jobs, %u renders, %u waits for a scene: "
          "accepted\n", total, jobs, renders, waits);
   total = 0;
   for (unsigned s = 1; s <= 4; ++s) {
      const unsigned count = submit_run(s, 0, 0, true);
      for (unsigned n = 1; n <= count; ++n, total += 2) {
         submit_run(s, n, REFUSED, true);
         submit_run(s, n, NO_MEMORY_, true);
      }
   }
   printf("%u single failures with renders: ok\n", total);
   SetEnvironmentVariableA("AGX_VK_SUBMIT", NULL);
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
