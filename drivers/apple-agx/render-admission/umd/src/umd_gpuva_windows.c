#include <windows.h>
#include <stdlib.h>
#include <wingdi.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#pragma warning(push)
#pragma warning(disable : 4201)
#include <d3d10umddi.h>
#pragma warning(pop)
#include "umd_internal.h"
#include "../../../mesa/winsys/agx_win32_wait.h"
#include "umd_residency_trim.h"
#include "umd_cpu_pool_rehome.h"
#include "apple_agx_g3_copy_abi.h"
#include "apple_agx_g3_copy_gate.h"
#include "apple_agx_g3_copy_query_receipt.h"
#include "apple_agx_g4_submit.h"
#include "apple_agx_g4_preflight.h"
#include "render_job_timing.h"
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
#include "render_qualification.h"
#endif

#ifdef APPLE_AGX_GPUVA_WINSYS

#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
static BOOL frame_process_is_dwm(void) {
  static volatile LONG cached = -1;
  LONG observed = InterlockedCompareExchange(&cached, 0, 0);
  if (observed < 0) {
    WCHAR executable[MAX_PATH];
    WCHAR *base = executable;
    DWORD length = GetModuleFileNameW(NULL, executable, ARRAYSIZE(executable));
    BOOL isDwm = FALSE;
    if (length != 0u && length < ARRAYSIZE(executable)) {
      for (DWORD index = 0u; index < length; ++index)
        if (executable[index] == L'\\' || executable[index] == L'/')
          base = &executable[index + 1u];
      isDwm = lstrcmpiW(base, L"dwm.exe") == 0;
    }
    observed = isDwm ? 1 : 0;
    InterlockedExchange(&cached, observed);
  }
  return observed == 1;
}

/* EXP974 measurement only. The diagnostic line carries pid/tid and QPC;
 * elapsed ticks use the reported frequency for offline per-submit joins. */
static void measure_g4_phase(UINT phase, LARGE_INTEGER start,
    UINT count, ULONGLONG bytes, HRESULT status) {
  LARGE_INTEGER end, frequency;
  UINT values[7];
  if (!frame_process_is_dwm()) return;
  (void)QueryPerformanceCounter(&end);
  (void)QueryPerformanceFrequency(&frequency);
  values[0]=phase;
  values[1]=(UINT)(end.QuadPart-start.QuadPart);
  values[2]=(UINT)((ULONGLONG)(end.QuadPart-start.QuadPart)>>32);
  values[3]=(UINT)frequency.QuadPart;
  values[4]=count;
  values[5]=(UINT)bytes;
  values[6]=(UINT)(bytes>>32);
  AdmissionUmdDiagnostic("measure-g4-phase",status,values,ARRAYSIZE(values));
}

#ifdef __cplusplus
extern "C"
#endif
ULONGLONG AdmissionUmdGpuvaFrameArm(ADMISSION_UMD_DEVICE *device,
    D3DKMT_HANDLE allocation, ULONGLONG canonicalVa) {
  ADMISSION_DWM_FRAME_ARM arm = {};
  D3DDDICB_ESCAPE request = {};
  HRESULT status;
  if (device == NULL || allocation == 0u || !frame_process_is_dwm())
    return canonicalVa;
  if (canonicalVa == 0ULL) {
    AcquireSRWLockShared(&device->ScreenBufferLock);
    for (UINT index = 0u; index < ADMISSION_UMD_SCREEN_BUFFER_SCAN(device); ++index)
      if (device->ScreenBuffers[index].Active &&
          device->ScreenBuffers[index].KernelAllocation == allocation) {
        canonicalVa = device->ScreenBuffers[index].CanonicalGpuVa;
        break;
      }
    ReleaseSRWLockShared(&device->ScreenBufferLock);
  }
  if (device->DwmFrameArmAttempted &&
      device->DwmFrameLastAllocation == allocation &&
      device->DwmFrameLastVa == canonicalVa)
    return canonicalVa;
  if (device->DwmFrameArmAttempts >= 8u)
    return canonicalVa;
  ++device->DwmFrameArmAttempts;
  if (device->KernelCallbacks == NULL ||
      device->KernelCallbacks->pfnEscapeCb == NULL ||
      device->Adapter == NULL || !device->Adapter->RuntimeAdapter.handle ||
      !device->RuntimeDevice.handle || !device->KernelContext)
    return canonicalVa;
  arm.Magic = ADMISSION_DWM_FRAME_ARM_MAGIC;
  arm.Version = ADMISSION_DWM_FRAME_VERSION;
  arm.Bytes = sizeof(arm);
  arm.OsProcessId = GetCurrentProcessId();
  arm.Allocation = allocation;
  arm.CanonicalGpuVa = canonicalVa;
  request.hDevice = device->RuntimeDevice.handle;
  request.hContext = device->KernelContext;
  /* This receipt only updates KMD CPU bookkeeping. Level-two hardware
   * synchronization would drain the adapter on the DWM submission path. */
  request.Flags.HardwareAccess = 0;
  request.pPrivateDriverData = &arm;
  request.PrivateDriverDataSize = sizeof(arm);
  unsigned wait_pfnEscapeCb_1=AdmissionUmdWaitBegin(AgxWaitFrameArmEscape);
  status = device->KernelCallbacks->pfnEscapeCb(
      device->Adapter->RuntimeAdapter.handle, &request);
  AdmissionUmdWaitEnd(wait_pfnEscapeCb_1);
  if (SUCCEEDED(status)) {
    device->DwmFrameArmAttempts = 0u;
    device->DwmFrameArmAttempted = TRUE;
    device->DwmFrameLastAllocation = allocation;
    device->DwmFrameLastVa = canonicalVa;
  }
  {
    UINT values[6] = {(UINT)allocation, (UINT)canonicalVa,
        (UINT)(canonicalVa >> 32), (UINT)(ULONG_PTR)device->KernelContext,
        (UINT)((ULONGLONG)(ULONG_PTR)device->KernelContext >> 32),
        (UINT)arm.OsProcessId};
    AdmissionUmdDiagnostic("measure-frame-arm", status, values, ARRAYSIZE(values));
  }
  return canonicalVa;
}
#endif


#define ADMISSION_UMD_WATCH_WINDOWS
#include "umd_va_watch.h"

/* Caller holds ScreenBufferLock. phase: 1 selection, 2 MakeResident result,
 * 3 submit snapshot, 5 Evict result. Empty match is explicit.
 * All pairs are low DWORD first. The token and allocation handle join BO
 * identity to the existing KMD VA/process mapping history. */
static void watch_slots(ADMISSION_UMD_DEVICE *device, UINT phase,
    const uint64_t *tokens, unsigned count, const D3DKMT_HANDLE *requested,
    unsigned pending, ULONGLONG fence, HRESULT hr) {
  const ULONGLONG watch=AdmissionUmdWatchVa();
  if(!watch) return;
  UINT matches=0;
  for(UINT i=0;i<ADMISSION_UMD_SCREEN_BUFFER_SCAN(device);++i) {
    const auto *slot=&device->ScreenBuffers[i];
    if(!slot->Active || !AdmissionUmdWatchContains(watch,slot->CanonicalGpuVa,slot->Bytes)) continue;
    UINT member=phase==3u && slot->CopyHeld ? 1u : 0u,called=0;
    for(unsigned j=0;j<count;++j) if(tokens[j]==slot->Token) member=1;
    for(unsigned j=0;j<pending;++j) if(requested[j]==slot->KernelAllocation) called=1;
    UINT v[]={phase,(UINT)slot->Token,(UINT)(slot->Token>>32),slot->KernelAllocation,
        (UINT)slot->CanonicalGpuVa,(UINT)(slot->CanonicalGpuVa>>32),
        (UINT)slot->Bytes,(UINT)(slot->Bytes>>32),member,called,
        (UINT)slot->Resident,(UINT)slot->SubmissionHolds,(UINT)fence,(UINT)(fence>>32),
        (UINT)slot->LastUseFence,(UINT)(slot->LastUseFence>>32)};
    AdmissionUmdDiagnostic("measure-watch-slot",hr,v,ARRAYSIZE(v));
    ++matches;
  }
  UINT summary[]={phase,(UINT)watch,(UINT)(watch>>32),matches,count,pending,
      (UINT)fence,(UINT)(fence>>32)};
  AdmissionUmdDiagnostic("measure-watch-set",hr,summary,ARRAYSIZE(summary));
}

/* EXP981 receipt-only: process-wide ring of GPU VA lifecycle operations
 * (all devices of this process share one GPU VA space). A failed copy slot
 * dumps every entry overlapping its canonical VA or naming its token. */
typedef struct _ADMISSION_UMD_VA_EVENT {
  LONGLONG Qpc; ULONGLONG Va, Bytes, Token; const void *Device;
  UINT Op; HRESULT Hr; D3DKMT_HANDLE Allocation;
} ADMISSION_UMD_VA_EVENT;
#define ADMISSION_UMD_VA_RING 8192u
static ADMISSION_UMD_VA_EVENT va_ring[ADMISSION_UMD_VA_RING];
static volatile LONG va_ring_next;
static void va_record(const void *device, UINT op, ULONGLONG token,
                      D3DKMT_HANDLE allocation, ULONGLONG va,
                      ULONGLONG bytes, HRESULT hr) {
  LARGE_INTEGER now; (void)QueryPerformanceCounter(&now);
  ADMISSION_UMD_VA_EVENT *e=&va_ring[(ULONG)InterlockedIncrement(&va_ring_next)%ADMISSION_UMD_VA_RING];
  e->Qpc=now.QuadPart;e->Va=va;e->Bytes=bytes;e->Token=token;e->Device=device;
  e->Op=op;e->Hr=hr;e->Allocation=allocation;
}
static void va_dump(const ADMISSION_UMD_DEVICE *device, ULONGLONG token, ULONGLONG va,
                    D3DKMT_HANDLE allocation) {
  LARGE_INTEGER now; (void)QueryPerformanceCounter(&now);
  LONG last=InterlockedCompareExchange(&va_ring_next,0,0); UINT emitted=0;
  ULONGLONG fences[8]={0}; UINT fenceCount=0;
  /* Pass 1: MakeResident fences that named this allocation (op 6). */
  for(LONG n=0;n<(LONG)ADMISSION_UMD_VA_RING && fenceCount<8u;++n) {
    const ADMISSION_UMD_VA_EVENT *e=&va_ring[(ULONG)(last-n)%ADMISSION_UMD_VA_RING];
    if(e->Qpc && e->Op==6u && allocation && e->Allocation==allocation && e->Bytes)
      fences[fenceCount++]=e->Bytes;
  }
  for(LONG n=0;n<(LONG)ADMISSION_UMD_VA_RING && emitted<64u;++n) {
    const ADMISSION_UMD_VA_EVENT *e=&va_ring[(ULONG)(last-n)%ADMISSION_UMD_VA_RING];
    BOOL match=FALSE;
    if(!e->Qpc) continue;
    if(e->Op==7u) { for(UINT f=0;f<fenceCount;++f) if(e->Bytes==fences[f]) match=TRUE; }
    else match=e->Token==token || (allocation && e->Allocation==allocation) ||
        (e->Op!=6u && e->Va<=va && va<e->Va+(e->Bytes?e->Bytes:1));
    if(!match) continue;
    UINT values[10]={e->Op,e->Device==device,(UINT)((now.QuadPart-e->Qpc)/2400),
        (UINT)e->Token,(UINT)(e->Va>>32),(UINT)e->Va,(UINT)e->Bytes,(UINT)e->Hr,
        (UINT)e->Allocation,(UINT)n};
    AdmissionUmdDiagnostic("reject-va-history",S_OK,values,ARRAYSIZE(values));
    ++emitted;
  }
}
void AdmissionUmdVaRecordDeallocate(const void *device, ULONGLONG token,
                                    D3DKMT_HANDLE allocation, ULONGLONG va,
                                    HRESULT hr) {
  va_record(device,4u,token,allocation,va,0,hr);
}

static ADMISSION_UMD_SCREEN_BUFFER *find_slot(ADMISSION_UMD_DEVICE *device,
                                             uint64_t token) {
  return AdmissionUmdSlotFind(&device->ScreenBuffers, token);
}

/* The slots of the submission being built: all that have CopyHeld. */
#define HELD_COUNT(device) ((device)->ScreenBuffers.Held.Count)
#define HELD_SLOT(device, i) \
  (&(device)->ScreenBuffers[(device)->ScreenBuffers.Held.Items[i]])

static void release_copies(ADMISSION_UMD_DEVICE *device,
                           const uint64_t *tokens,unsigned count) {
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  for(unsigned i=0;i<count;++i) {
    auto *slot=find_slot(device,tokens[i]);
    /* EXP1093: a queued submission already dropped CopyHeld (its slots may
     * join the next one); each retired or rolled-back set drops one hold. */
    if(!slot) continue;
    slot->CopyHeld=FALSE;
    if(slot->SubmissionHolds) --slot->SubmissionHolds;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
}

static D3DKMT_HANDLE allocation_handle(ADMISSION_UMD_DEVICE *device,
                                       uint64_t token) {
  D3DKMT_HANDLE handle = 0;
  if (!device || device->Magic != ADMISSION_UMD_DEVICE_MAGIC ||
      !token || device->ScreenClosing) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  /* Active tokens are unique: the slot find_slot returns is the only one. */
  ADMISSION_UMD_SCREEN_BUFFER *slot = find_slot(device, token);
  if (slot && !slot->Transition) handle = slot->KernelAllocation;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return handle;
}

/* D3D12 C4b: the kernel allocation behind a screen-buffer token, for the
 * D3D12 runtime's CheckExistingResourceAllocationInfo. */
D3DKMT_HANDLE AdmissionUmdScreenKernelAllocation(ADMISSION_UMD_DEVICE *device,
                                                 uint64_t token) {
  return allocation_handle(device, token);
}

static int reserve_va(void *context, uint64_t bytes, uint64_t minimum,
                      uint64_t maximum, uint64_t *va) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  D3DDDI_RESERVEGPUVIRTUALADDRESS request = {};
  if (!device || !va || !bytes || !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnReserveGpuVirtualAddressCb) return 0;
  request.hAdapter = 0;
  request.MinimumAddress = minimum;
  request.MaximumAddress = maximum;
  request.Size = bytes;
  unsigned wait_pfnReserveGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitReserveGpuVa);
  HRESULT hr = device->KernelCallbacks->pfnReserveGpuVirtualAddressCb(
      device->RuntimeDevice.handle, &request);
  AdmissionUmdWaitEnd(wait_pfnReserveGpuVirtualAddressCb);
  {
    UINT values[5] = {(UINT)(bytes >> 16), (UINT)(minimum >> 16),
                      (UINT)(maximum >> 32), request.hAdapter != 0u,
                      request.VirtualAddress != 0u};
    AdmissionUmdDiagnostic("g4-native-reserve-va-cb", hr, values,
                           ARRAYSIZE(values));
  }
  va_record(device,1u,0,0,request.VirtualAddress,bytes,hr);
  if (FAILED(hr) || !request.VirtualAddress) return 0;
  *va = request.VirtualAddress;
  return 1;
}

static int wait_paging(void *context, uint64_t fence);
/* EXP1043 diagnostic: attribute each paging-fence CPU wait to its caller and
 * to the slot it serves (site in the phase-2 count, slot shape in bytes). */
static int wait_paging_at(ADMISSION_UMD_DEVICE *device, uint64_t fence,
                          UINT site, uint64_t token);
static bool defer_residency(ADMISSION_UMD_DEVICE *device, uint64_t token,
                            uint64_t fence);

/* M2-f11 (EXP1271): drop the persistent residency reference (EXP978) of idle
 * GPU-local (including private CPU staging) or unmapped SystemDirect slots,
 * least recently used first, until Want bytes are covered
 * (umd_residency_trim.h). Returns the bytes dropped and their slot count.
 * rc107: Eager asks VidMm to page the slots out now (EvictOnlyIfNecessary=0,
 * EXP1124) so the pool has room before a CPU-visible allocation is paged
 * back in (umd_cpu_pool_rehome.h); budget trims stay lazy. */
static ULONGLONG trim_residency_with(ADMISSION_UMD_DEVICE *device, ULONGLONG want,
                                     UINT *trimmed, bool eager) {
  UINT n=ADMISSION_UMD_SCREEN_BUFFER_SCAN(device), count=0u;
  ULONGLONG covered=0ull;
  HRESULT hr=E_FAIL;
  *trimmed=0u;
  /* RC4 discriminator: D3D12 queue owners use this device storage. Keep
   * every persistent reference, including internal BOs whose GPU reachability
   * is not yet proven by the fault trace. Other APIs retain budget trimming.
   * Set before launching the app; only the exact value 1 opts in. A budget
   * refusal then propagates through residency_request without an eviction.
   * This is not a replacement for application MakeResident/Evict DDIs. */
  if(device->BorrowedContext) {
    char disable[2]={};
    if(GetEnvironmentVariableA("APPLE_AGX_D3D12_DISABLE_TRIM",disable,
        sizeof(disable))==1u && disable[0]=='1') {
      AdmissionUmdDiagnostic("measure-d3d12-trim-disabled",S_OK,NULL,0u);
      return 0ull;
    }
  }
  if(!n || !device->KernelCallbacks->pfnEvictCb) return 0ull;
  /* DEFER-MAP: a slot whose map is still pending may be chosen below. */
  if(!AdmissionUmdGpuvaSettlePaging(device,ADMISSION_UMD_SETTLE_TRIM)) return 0ull;
  auto *view=(ADMISSION_UMD_TRIM_SLOT *)HeapAlloc(GetProcessHeap(),
      HEAP_ZERO_MEMORY,(SIZE_T)n*sizeof(ADMISSION_UMD_TRIM_SLOT));
  auto *chosen=(UINT *)HeapAlloc(GetProcessHeap(),0,(SIZE_T)n*sizeof(UINT));
  auto *handles=(D3DKMT_HANDLE *)HeapAlloc(GetProcessHeap(),0,
      (SIZE_T)n*sizeof(D3DKMT_HANDLE));
  auto *tokens=(uint64_t *)HeapAlloc(GetProcessHeap(),0,(SIZE_T)n*sizeof(uint64_t));
  if(view && chosen && handles && tokens) {
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    for(UINT i=0;i<n;++i) {
      const auto *slot=&device->ScreenBuffers[i];
      auto *v=&view[i];
      v->Active=slot->Active;v->Resident=slot->Resident;
      v->Transition=slot->Transition;v->CopyHeld=slot->CopyHeld;
      v->Mapped=slot->Mapped;v->Direct=slot->Direct;
      /* T13 maps VirtualAlloc storage without locking the canonical BO.
       * Its CPU pointer remains usable while VidMm evicts that BO. */
      v->PrivateCpuMap=slot->HeapStaging && slot->PrivateStaging != NULL &&
          !slot->StagingAllocation;
      v->SystemDirect=slot->SystemDirect;v->Borrowed=slot->Borrowed;
      v->KmtResidencyHeld=slot->KmtResidencyHeld;
      v->SubmissionHolds=slot->SubmissionHolds;v->SourceHolds=slot->SourceHolds;
      v->KernelAllocation=slot->KernelAllocation;
      v->Bytes=slot->Bytes;
      v->LastUseFence=AdmissionUmdTrimRecency(slot->LastUseFence,slot->TrimRecency);
    }
    count=AdmissionUmdTrimChoose(view,n,want,chosen,&covered);
    for(UINT i=0;i<count;++i) {
      handles[i]=device->ScreenBuffers[chosen[i]].KernelAllocation;
      tokens[i]=device->ScreenBuffers[chosen[i]].Token;
      /* Reserve under the selection lock: otherwise make_resident can take
       * a submission hold and skip its callback while Resident is still
       * TRUE, just before this trim drops that residency reference. */
      device->ScreenBuffers[chosen[i]].Transition=TRUE;
      if(AdmissionUmdWatchVa()) {
        const auto *slot=&device->ScreenBuffers[chosen[i]];
        UINT v[]={(UINT)slot->Token,(UINT)(slot->Token>>32),slot->KernelAllocation,
            (UINT)slot->CanonicalGpuVa,(UINT)(slot->CanonicalGpuVa>>32),
            (UINT)slot->Bytes,(UINT)(slot->Bytes>>32)};
        AdmissionUmdDiagnostic("measure-watch-trim",S_OK,v,ARRAYSIZE(v));
      }
    }
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  }
  if(count) {
    D3DDDICB_EVICT evict={};
    /* EXP1124: drop the references only; VidMm pages out what it needs. */
    evict.Flags.EvictOnlyIfNecessary=eager ? 0u : 1u;
    evict.NumAllocations=count;evict.AllocationList=handles;
    unsigned wait_pfnEvictCb=AdmissionUmdWaitBegin(AgxWaitEvict);
    hr=device->KernelCallbacks->pfnEvictCb(device->RuntimeDevice.handle,&evict);
    AdmissionUmdWaitEnd(wait_pfnEvictCb);
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    for(UINT i=0;i<count;++i) {
      auto *slot=&device->ScreenBuffers[chosen[i]];
      if(slot->Token==tokens[i] && slot->KernelAllocation==handles[i]) {
        if(SUCCEEDED(hr)) slot->Resident=FALSE;
        slot->Transition=FALSE;
      }
    }
    watch_slots(device,5u,tokens,count,handles,count,0,hr);
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    if(SUCCEEDED(hr)) {
      for(UINT i=0;i<count;++i)
        va_record(device,8u,tokens[i],handles[i],0,view[chosen[i]].Bytes,hr);
    }
    /* rc107 appends value 7: 1 for an eager (rehome) trim. */
    UINT values[8]={count,(UINT)covered,(UINT)(covered>>32),(UINT)want,
        (UINT)(want>>32),(UINT)evict.NumBytesToTrim,
        (UINT)(evict.NumBytesToTrim>>32),eager ? 1u : 0u};
    AdmissionUmdDiagnostic("measure-trim",hr,values,ARRAYSIZE(values));
  }
  if(view) HeapFree(GetProcessHeap(),0,view);
  if(chosen) HeapFree(GetProcessHeap(),0,chosen);
  if(handles) HeapFree(GetProcessHeap(),0,handles);
  if(tokens) HeapFree(GetProcessHeap(),0,tokens);
  if(!count || FAILED(hr)) return 0ull;
  *trimmed=count;
  return covered;
}

/* Memory was short: MakeResident had to trim, or a CPU-visible buffer lay
 * outside the pool. From here on AdmissionUmdGpuvaDeferCpuPoolMap leaves no
 * proof to a submission, which has one try where a map has seven
 * (pressure_retry, agx_win32_asahi_bo.c). Never cleared: nothing tells that the shortage is
 * over. A MakeResident that needs no trim answers for its own bytes and for
 * the budget of this process, not for the room in the pool, which all
 * processes share, and a buffer found in the pool answers only for itself. */
static void pool_pressure(ADMISSION_UMD_DEVICE *device) {
  if (!device->PoolPressure) InterlockedExchange(&device->PoolPressure, 1);
}

static ULONGLONG trim_residency(ADMISSION_UMD_DEVICE *device, ULONGLONG want,
                                UINT *trimmed) {
  return trim_residency_with(device, want, trimmed, false);
}

/* M2-f11: pfnMakeResidentCb under the budget contract (Microsoft,
 * PFND3DDDI_MAKERESIDENTCB). E_OUTOFMEMORY changed no residency count; trim
 * NumBytesToTrim bytes of idle slots and retry, until the request succeeds or
 * nothing more can be trimmed. The final result is the caller's. */
static HRESULT residency_request(ADMISSION_UMD_DEVICE *device,
    D3DDDI_MAKERESIDENT *request, D3DKMT_HANDLE *handles, UINT count,
    UINT *priorities) {
  UINT rounds=0u, trimmed=0u;
  ULONGLONG trimmedBytes=0ull;
  bool cantTrimFurther=false;
  char cantTrimOption[2]={0};
  const bool allowCantTrimFurther=
      GetEnvironmentVariableA("APPLE_AGX_UMD_CANT_TRIM_FURTHER",
          cantTrimOption,sizeof(cantTrimOption))!=1u || cantTrimOption[0]!='0';
  HRESULT hr;
  for(;;) {
    ZeroMemory(request,sizeof(*request));
    request->hPagingQueue=device->PagingQueue;
    request->NumAllocations=count;request->AllocationList=handles;
    request->PriorityList=priorities;
    request->Flags.CantTrimFurther=cantTrimFurther;
    unsigned wait_pfnMakeResidentCb_1=AdmissionUmdWaitBegin(AgxWaitMakeResident);
    hr=device->KernelCallbacks->pfnMakeResidentCb(
        device->RuntimeDevice.handle,request);
    AdmissionUmdWaitEnd(wait_pfnMakeResidentCb_1);
    if(cantTrimFurther || (!allowCantTrimFurther && hr==E_OUTOFMEMORY)) {
      UINT values[3]={count,(UINT)cantTrimFurther,rounds};
      AdmissionUmdDiagnostic("measure-make-resident-cant-trim",hr,values,
                             ARRAYSIZE(values));
    }
    if(hr!=E_OUTOFMEMORY || cantTrimFurther ||
       rounds>=ADMISSION_UMD_TRIM_ROUNDS) break;
    pool_pressure(device);
    UINT slots=0u;
    /* Exhaust eligible idle references on the last bounded trim round;
     * otherwise the round cap could prevent the final overbudget request. */
    const bool lastRound=rounds+1u==ADMISSION_UMD_TRIM_ROUNDS;
    ULONGLONG freed=trim_residency(device,
        lastRound && allowCantTrimFurther ? ~0ull : request->NumBytesToTrim,&slots);
    ++rounds;
    if(!slots) {
      /* The current process budget is not the maximum budget. WDK's
       * CantTrimFurther lets VidMm arbitrate pressure across devices after
       * our idle references are exhausted. Try once, preserve its paging
       * fence, and propagate a maximum-budget refusal without MustSucceed. */
      if(!allowCantTrimFurther) break;
      cantTrimFurther=true;
      continue;
    }
    trimmed+=slots;trimmedBytes+=freed;
    if(lastRound && allowCantTrimFurther) cantTrimFurther=true;
  }
  if(FAILED(hr) && hr!=E_PENDING) {
    UINT values[8]={count,rounds,trimmed,(UINT)trimmedBytes,
        (UINT)(trimmedBytes>>32),(UINT)request->NumBytesToTrim,
        (UINT)(request->NumBytesToTrim>>32),request->NumAllocations};
    AdmissionUmdDiagnostic("reject-make-resident",hr,values,ARRAYSIZE(values));
  } else if(rounds) {
    UINT values[5]={count,rounds,trimmed,(UINT)trimmedBytes,
        (UINT)(trimmedBytes>>32)};
    AdmissionUmdDiagnostic("measure-make-resident-trimmed",hr,values,
                           ARRAYSIZE(values));
  }
  return hr;
}

/* RC85 receipt-only (EXP2000b/2006b/2008b/2015b: one 129 MiB BO bind took
 * 25-31 s of GravityMark's first frame; measure-bo-create cannot say where):
 * map_va emits measure-gpuva-map-time {MiB, residency us (resident_before_map:
 * MakeResident, its trims and its paging-fence wait), MapGpuVirtualAddress
 * us} when the two took at least 10 ms, and wait_paging, the bind's own
 * paging-fence wait, measure-gpuva-paging-wait {us, site, fence}. The trims'
 * receipts (measure-trim, measure-make-resident-trimmed) inside the
 * residency part mark where MakeResident ended and its paging wait began. */
static UINT qpc_us(LONGLONG ticks) {
  LARGE_INTEGER frequency;
  (void)QueryPerformanceFrequency(&frequency);
  if (ticks <= 0 || frequency.QuadPart <= 0) return 0u;
  const ULONGLONG us = (ULONGLONG)ticks * 1000000ull / (ULONGLONG)frequency.QuadPart;
  return us > 0xffffffffull ? 0xffffffffu : (UINT)us;
}
static bool qpc_at_least_10ms(LONGLONG ticks) {
  LARGE_INTEGER frequency;
  (void)QueryPerformanceFrequency(&frequency);
  return frequency.QuadPart > 0 && ticks >= frequency.QuadPart / 100;
}
/* EXP1004: VidMm writes invalid PTEs when it maps a non-resident allocation
 * and, for fresh BOs, did not re-send valid ones after the later persistent
 * MakeResident (EXP1001 leaf ring; EXP1003 touch did not repair them). Take
 * the slot's persistent residency reference first, so the Map paging
 * operation writes valid entries. Best effort: on failure the mapping
 * proceeds as before and make_resident takes the reference later.
 * The entries EXP1001 found invalid belonged to a device already in error
 * after a refused submission (EXP1011 re-analysis, EXP1012), so they do not
 * show that the CPU must wait here. may_defer (map_va, never an alias): with
 * DEFER-MAP level 2 the map is queued behind this MakeResident instead. The
 * range's entries may be invalid until both fences are reached. */
static void resident_before_map(ADMISSION_UMD_DEVICE *device, uint64_t token,
                                D3DKMT_HANDLE handle, bool may_defer) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool needed=slot && !slot->Resident && slot->KernelAllocation==handle;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!needed || !device->KernelCallbacks->pfnMakeResidentCb) return;
  UINT priority=D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  D3DDDI_MAKERESIDENT request={};
  HRESULT hr=residency_request(device,&request,&handle,1u,&priority);
  va_record(device,6u,token,handle,0,request.PagingFenceValue,hr);
  if(FAILED(hr) && hr!=E_PENDING) return;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  slot=find_slot(device,token);
  if(slot && slot->KernelAllocation==handle) {
    slot->Resident=TRUE;slot->TrimRecency=device->NextRenderFence+1u;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  /* Resident owns the accepted reference, not proof that paging finished.
   * Keep it for teardown, but never let a failed/missing fence turn into the
   * Resident fast path on a later map or submission. The callback contract
   * also requires waiting a nonzero fence returned with S_OK. */
  if((hr==E_PENDING && !request.PagingFenceValue) ||
     (request.PagingFenceValue &&
      !(may_defer && defer_residency(device,token,request.PagingFenceValue)) &&
      !wait_paging_at(device,request.PagingFenceValue,2u,token))) {
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    device->DrawTerminal=TRUE;
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  }
}

static int map_va(void *context, uint64_t token, uint64_t va,
                  uint64_t pages, unsigned protection, uint64_t *fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  D3DDDI_MAPGPUVIRTUALADDRESS request = {};
  if (!device || !fence || device->DrawTerminal || !device->PagingQueue ||
      !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnMapGpuVirtualAddressCb) return 0;
  request.hAllocation = allocation_handle(device, token);
  if (!request.hAllocation) return 0;
  LARGE_INTEGER bind_start = {}, map_start = {}, map_end = {};
  (void)QueryPerformanceCounter(&bind_start);
  resident_before_map(device, token, request.hAllocation, true);
  if (device->DrawTerminal) return 3; /* Accepted residency is uncertain. */
  request.hPagingQueue = device->PagingQueue;
  request.BaseAddress = va;
  request.OffsetInPages = 0;
  request.SizeInPages = pages;
  request.Protection.Write = (protection & AGX_GPUVA_MAP_WRITE) != 0;
  request.Protection.Execute = (protection & AGX_GPUVA_MAP_EXECUTE) != 0;
  unsigned wait_pfnMapGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitMapGpuVa);
  (void)QueryPerformanceCounter(&map_start);
  HRESULT hr = device->KernelCallbacks->pfnMapGpuVirtualAddressCb(
      device->RuntimeDevice.handle, &request);
  (void)QueryPerformanceCounter(&map_end);
  AdmissionUmdWaitEnd(wait_pfnMapGpuVirtualAddressCb);
  if (qpc_at_least_10ms(map_end.QuadPart - bind_start.QuadPart)) {
    UINT values[3] = {(UINT)(pages >> 8), qpc_us(map_start.QuadPart - bind_start.QuadPart),
                      qpc_us(map_end.QuadPart - map_start.QuadPart)};
    AdmissionUmdDiagnostic("measure-gpuva-map-time", hr, values, ARRAYSIZE(values));
  }
  {
    UINT values[5] = {request.hAllocation != 0u,
                      request.hPagingQueue != 0u, (UINT)pages,
                      request.VirtualAddress == va,
                      request.PagingFenceValue != 0u};
    AdmissionUmdDiagnostic("g4-native-map-va-cb", hr, values,
                           ARRAYSIZE(values));
  }
  va_record(device,2u,token,request.hAllocation,va,pages<<12,hr);
  device->PagingWaitToken = token;
  device->PagingDeferToken = 0;
  if (FAILED(hr) && hr != E_PENDING) return 0;
  if (request.VirtualAddress != va) return 3;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  /* EXP981: a second mapping of the same slot replaces its canonical VA. */
  if(slot && slot->CanonicalGpuVa && slot->CanonicalGpuVa!=va)
    va_record(device,5u,token,request.hAllocation,slot->CanonicalGpuVa,0,S_OK);
  if(slot) slot->CanonicalGpuVa=va;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  *fence = request.PagingFenceValue;
  /* An accepted map with a fence: the bind now calls wait_paging for it. A
   * refused one leaves no token, or the next submission's MakeResident fence
   * would be taken for a deferred map. */
  if (*fence) device->PagingDeferToken = token;
  return hr == E_PENDING ? 2 : 1;
}

/* C53 B4: grows the alias table (doubling) to at least need entries; under
 * the exclusive ScreenBufferLock. 0 if it cannot grow. */
static int alias_reserve(ADMISSION_UMD_DEVICE *device, unsigned need) {
  unsigned capacity = device->VaAliasCapacity ? device->VaAliasCapacity
                                              : ADMISSION_UMD_VA_ALIAS_INITIAL;
  void *grown;
  if (!need) return 0;
  if (need <= device->VaAliasCapacity) return 1;
  while (capacity < need) {
    if (capacity > 0x7fffffffu ||
        capacity > (((SIZE_T)-1) / sizeof(*device->VaAliases)) / 2u) return 0;
    capacity *= 2u;
  }
  grown = device->VaAliases ?
      HeapReAlloc(GetProcessHeap(), 0, device->VaAliases,
                  (SIZE_T)capacity * sizeof(*device->VaAliases)) :
      HeapAlloc(GetProcessHeap(), 0, (SIZE_T)capacity * sizeof(*device->VaAliases));
  if (!grown) return 0;
  device->VaAliases = (ADMISSION_UMD_VA_ALIAS *)grown;
  device->VaAliasCapacity = capacity;
  return 1;
}

/* C53 B0: a tile alias of a slot allocation at an allocation offset in a
 * reserved range. The slot's canonical VA is not touched; the alias is
 * recorded (room checked before the map) so that free_va drops it and
 * replace_canonical maps it again onto the fresh allocation. */
static int map_va_at(void *context, uint64_t token, uint64_t va,
                     uint64_t offset_pages, uint64_t pages, unsigned protection,
                     uint64_t *fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  D3DDDI_MAPGPUVIRTUALADDRESS request = {};
  if (!device || !fence || !pages || device->DrawTerminal || !device->PagingQueue ||
      !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnMapGpuVirtualAddressCb) return 0;
  request.hAllocation = allocation_handle(device, token);
  if (!request.hAllocation) return 0;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  const int room = alias_reserve(device, AdmissionUmdVaAliasNeed(
      device->VaAliases, device->VaAliasCount, va, pages * ADMISSION_UMD_VA_ALIAS_PAGE));
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if (!room) return 0;
  resident_before_map(device, token, request.hAllocation, false);
  if (device->DrawTerminal) return 3; /* Accepted residency is uncertain. */
  request.hPagingQueue = device->PagingQueue;
  request.BaseAddress = va;
  request.OffsetInPages = offset_pages;
  request.SizeInPages = pages;
  request.Protection.Write = (protection & AGX_GPUVA_MAP_WRITE) != 0;
  request.Protection.Execute = (protection & AGX_GPUVA_MAP_EXECUTE) != 0;
  unsigned wait_pfnMapGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitMapGpuVa);
  HRESULT hr = device->KernelCallbacks->pfnMapGpuVirtualAddressCb(
      device->RuntimeDevice.handle, &request);
  AdmissionUmdWaitEnd(wait_pfnMapGpuVirtualAddressCb);
  {
    UINT values[5] = {(UINT)offset_pages, (UINT)pages,
                      request.VirtualAddress == va,
                      request.PagingFenceValue != 0u, device->VaAliasCount};
    AdmissionUmdDiagnostic("g4-native-map-va-at-cb", hr, values,
                           ARRAYSIZE(values));
  }
  va_record(device,7u,token,request.hAllocation,va,pages<<12,hr);
  device->PagingWaitToken = token;
  if (FAILED(hr) && hr != E_PENDING) return 0;
  if (request.VirtualAddress != va) return 3;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  ADMISSION_UMD_VA_ALIAS alias = {token, va, offset_pages, pages, protection};
  const int recorded = AdmissionUmdVaAliasAdd(device->VaAliases, &device->VaAliasCount,
                                              device->VaAliasCapacity, &alias);
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  /* checked above under the same single-threaded GPUVA serialization */
  if (!recorded) return 3;
  *fence = request.PagingFenceValue;
  return hr == E_PENDING ? 2 : 1;
}

static int free_va(void *context, uint64_t va, uint64_t bytes) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  D3DDDICB_FREEGPUVIRTUALADDRESS request = {};
  if (!device || !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnFreeGpuVirtualAddressCb) return 0;
  /* DEFER-MAP: the range may still be the target of a pending map. */
  if (!AdmissionUmdGpuvaSettlePaging(device, ADMISSION_UMD_SETTLE_FREE_VA)) return 0;
  request.BaseAddress = va;
  request.Size = bytes;
  unsigned wait_pfnFreeGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitFreeGpuVa);
  HRESULT hr = device->KernelCallbacks->pfnFreeGpuVirtualAddressCb(
      device->RuntimeDevice.handle, &request);
  AdmissionUmdWaitEnd(wait_pfnFreeGpuVirtualAddressCb);
  va_record(device,3u,0,0,va,bytes,hr);
  if (SUCCEEDED(hr) && device->VaAliasCount) {
    /* C53 B0: a freed range keeps no alias (a cut never needs more room
     * than the whole-range removal frees: the range starts at a mapping) */
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    (void)AdmissionUmdVaAliasCut(device->VaAliases, &device->VaAliasCount,
                                 device->VaAliasCapacity, va, bytes);
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  }
  return SUCCEEDED(hr);
}

static D3DKMT_HANDLE *translate_handles(ADMISSION_UMD_DEVICE *device,
                                        const uint64_t *tokens, unsigned count) {
  if (!device || !tokens || !count)
    return NULL;
  D3DKMT_HANDLE *handles = (D3DKMT_HANDLE *)HeapAlloc(
      GetProcessHeap(), 0, (SIZE_T)count * sizeof(*handles));
  if (!handles) { device->GpuvaFailure = E_OUTOFMEMORY; return NULL; }
  for (unsigned i = 0; i < count; ++i) {
    handles[i] = allocation_handle(device, tokens[i]);
    if (!handles[i]) {
      HeapFree(GetProcessHeap(), 0, handles);
      return NULL;
    }
  }
  return handles;
}

/* EXP978: the end of a submission releases only its copy holds. Residency is
 * a persistent per-slot reference (see make_resident); evicting after every
 * submit made VidMm page the whole working set out and back in (~350 MB/s
 * each way in EXP977 ETW), stalling paging waits and invalidating PTEs. */
static int evict(void *context, const uint64_t *tokens, unsigned count) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  if (!device) return 0;
  release_copies(device,tokens,count);
  return 1;
}

/* Called after the winsys waited the MakeResident fence, before Submit.
 * DEFER-MAP: Resident may still have a deferred fence; submit() settles it.
 * SubmissionHolds excludes trim until retirement; inspect under its lock. */
int AdmissionUmdGpuvaValidateRefResident(void *context, uint64_t token) {
  ADMISSION_UMD_DEVICE *device=(ADMISSION_UMD_DEVICE *)context;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  int valid=slot && slot->Resident && slot->CopyHeld && slot->SubmissionHolds &&
      !slot->Transition && slot->CanonicalGpuVa && !device->DrawTerminal;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return valid;
}

static int make_resident(void *context, const uint64_t *tokens,
                         unsigned count, uint64_t *fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER phase_start;
  (void)QueryPerformanceCounter(&phase_start);
#endif
  if (!device || !fence || !device->PagingQueue ||
      !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnMakeResidentCb) return 0;
  if (!device->DrawTerminal) device->GpuvaFailure = S_OK;
  D3DKMT_HANDLE *handles = translate_handles(device, tokens, count);
  if (!handles) return 0;
  UINT *priorities = (UINT *)HeapAlloc(GetProcessHeap(), 0,
                                      (SIZE_T)count * 2u * sizeof(*priorities));
  UINT *order = priorities ? priorities + count : NULL; /* slot of handles[i] */
  if (!priorities) {
    device->GpuvaFailure = E_OUTOFMEMORY;
    HeapFree(GetProcessHeap(), 0, handles);
    return 0;
  }
  for (unsigned i = 0; i < count; ++i)
    priorities[i] = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  bool valid=!device->DrawTerminal && !device->ScreenClosing;
  for(UINT i=0;valid && i<HELD_COUNT(device);++i)
    if(HELD_SLOT(device,i)->CopyHeld) valid=false;
  for(unsigned i=0;valid && i<count;++i) {
    auto *slot=find_slot(device,tokens[i]);
    /* EXP1093: only the other submissions still in flight may hold it
     * (Q19: at most the selected window minus one; the winsys
     * retires the oldest one before a new submission). */
    valid=slot && !slot->Transition && !slot->CopyHeld &&
        !slot->SourceHolds &&
        slot->SubmissionHolds<AgxSubmissionWindowLimit(device->SubmissionWindow) &&
        (slot->StagingAllocation || slot->PrivateStaging || slot->Direct ||
         slot->SystemDirect) &&
        slot->CanonicalGpuVa &&
        (!slot->Mapped || slot->SystemDirect ||
         (slot->NativeBo && slot->NativeMapRelease));
  }
  auto *held=&device->ScreenBuffers.Held;
  if(valid) {
    held->Count=0u;
    valid=AdmissionUmdSlotListReserve(held,count);
    if(!valid) device->GpuvaFailure=E_OUTOFMEMORY;
  }
  if(valid) for(unsigned i=0;i<count;++i) {
    auto *slot=find_slot(device,tokens[i]);slot->CopyHeld=TRUE;++slot->SubmissionHolds;
    held->Items[held->Count++]=AdmissionUmdSlotIndexOf(&device->ScreenBuffers,slot);
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if(!valid) {
    HeapFree(GetProcessHeap(),0,priorities);HeapFree(GetProcessHeap(),0,handles);
    return 0;
  }
  /* Only slots without their persistent residency reference need a call. */
  unsigned pending=0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  for(unsigned i=0;i<count;++i) {
    auto *slot=find_slot(device,tokens[i]);
    if(slot && !slot->Resident) {
      order[pending]=AdmissionUmdSlotIndexOf(&device->ScreenBuffers,slot);
      handles[pending++]=handles[i];
    }
  }
  watch_slots(device,1u,tokens,count,handles,pending,0,S_OK);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!pending) {
    HeapFree(GetProcessHeap(), 0, priorities);
    HeapFree(GetProcessHeap(), 0, handles);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    measure_g4_phase(1u,phase_start,0u,0u,S_OK);
#endif
    *fence = 0;
    return 1;
  }
  D3DDDI_MAKERESIDENT request = {};
  HRESULT hr = residency_request(device, &request, handles, pending, priorities);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  measure_g4_phase(1u,phase_start,pending,0u,hr);
#endif
  /* EXP983: one ring entry per allocation named by this MakeResident. */
  for(unsigned i=0;i<pending;++i)
    va_record(device,6u,0,handles[i],0,request.PagingFenceValue,hr);
  /* Allocations the runtime accepted now hold a residency reference, even
   * when the call failed part-way: record them so it is never taken twice. */
  unsigned accepted = (SUCCEEDED(hr) || hr == E_PENDING) ? pending :
      (request.NumAllocations < pending ? request.NumAllocations : 0u);
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  for(unsigned i=0;i<accepted;++i) {
    auto *slot=&device->ScreenBuffers[order[i]];
    if(slot->Active && !slot->Resident && slot->KernelAllocation==handles[i])
      {slot->Resident=TRUE;slot->TrimRecency=device->NextRenderFence+1u;}
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  AcquireSRWLockShared(&device->ScreenBufferLock);
  watch_slots(device,2u,tokens,count,handles,pending,request.PagingFenceValue,hr);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  HeapFree(GetProcessHeap(), 0, priorities);
  HeapFree(GetProcessHeap(), 0, handles);
  if ((FAILED(hr) && hr != E_PENDING) || request.NumAllocations != pending) {
    device->GpuvaFailure = FAILED(hr) && hr != E_PENDING ? hr : E_FAIL;
    if(accepted) {
      /* Some references were accepted but their paging completion is not
       * established. Tell the winsys to retain the whole set; otherwise a
       * retry can see Resident and skip the uncompleted paging fence. */
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      device->DrawTerminal=TRUE;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      return 3;
    }
    release_copies(device,tokens,count);return 0;
  }
  if(hr==E_PENDING && !request.PagingFenceValue) {
    device->DrawTerminal=TRUE;return 3;
  }
  *fence = request.PagingFenceValue;
  return hr == E_PENDING ? 2 : 1;
}

/* RC68: record that the render fence reached `fence` (monotonic max; a
 * lost race only keeps a lower value, which weakens no proof). */
static void render_fence_reached(ADMISSION_UMD_DEVICE *device, uint64_t fence) {
  LONG64 seen = InterlockedCompareExchange64(&device->RenderCompletedFence, 0, 0);
  while ((uint64_t)seen < fence) {
    const LONG64 prior = InterlockedCompareExchange64(&device->RenderCompletedFence,
                                                      (LONG64)fence, seen);
    if (prior == seen) break;
    seen = prior;
  }
}

static int wait_object(ADMISSION_UMD_DEVICE *device,
                       D3DKMT_HANDLE object, uint64_t fence) {
  D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU request = {};
  if (!device || !object || !fence || !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnWaitForSynchronizationObjectFromCpuCb)
    return 0;
#if defined(_WIN64)
  /* Q18: CreatePagingQueue supplies a read-only monitored-fence mapping.
   * Observing completion satisfies the same dependency as the callback;
   * Resident alone does not. Never modify this page or the render cache.
   * Keep the callback on x86 (a plain 64-bit load can tear), on removal,
   * and whenever paging is still pending. */
  if (device->PagingWaitCompleted && object == device->PagingSyncObject &&
      device->PagingFenceAddress && !device->DrawTerminal &&
      (((ULONG_PTR)device->PagingFenceAddress & 7u) == 0u)) {
    uint64_t completed = (uint64_t)ReadAcquire64(
        (const volatile LONG64 *)device->PagingFenceAddress);
    if (completed != UINT64_MAX && completed >= fence)
      return 1;
  }
  /* The monitored fence has a read-only CPU mapping. Acquire its completed
   * value without entering Windows when the condition is already satisfied.
   * Keep runtime waits on x86, where a plain 64-bit load can tear. */
  if (object == device->RenderSyncObject && device->RenderFenceAddress &&
      !device->DrawTerminal &&
      (((ULONG_PTR)device->RenderFenceAddress & 7u) == 0u)) {
    uint64_t completed = (uint64_t)ReadAcquire64(
        (const volatile LONG64 *)device->RenderFenceAddress);
    if (completed != UINT64_MAX && completed >= fence) {
      render_fence_reached(device, fence);
      return 1;
    }
  }
#endif
  request.ObjectCount = 1;
  request.ObjectHandleArray = &object;
  request.FenceValueArray = &fence;
  unsigned wait_token=AdmissionUmdWaitBegin(device && object==device->PagingSyncObject ?
      AgxWaitPagingFence : AgxWaitRenderFence);
  HRESULT status=device->KernelCallbacks->pfnWaitForSynchronizationObjectFromCpuCb(
      device->RuntimeDevice.handle, &request);
  AdmissionUmdWaitEnd(wait_token);
  if (SUCCEEDED(status) && object == device->RenderSyncObject)
    render_fence_reached(device, fence);
  return SUCCEEDED(status);
}

/* DEFER-MAP: *mark = max(*mark, fence). */
static void paging_mark(volatile LONG64 *mark, uint64_t fence) {
  LONG64 seen = InterlockedCompareExchange64(mark, 0, 0);
  while ((uint64_t)seen < fence) {
    const LONG64 prior = InterlockedCompareExchange64(mark, (LONG64)fence, seen);
    if (prior == seen) break;
    seen = prior;
  }
}

/* A pfnLockCb or a paging-fence wait of 1 ms or more, with the buffer it was
 * for. Site: 0 for a lock, else as wait_paging_at. Token 0, or a slot that is
 * gone: class, KiB and label are 0. A buffer has no label before its creation
 * is complete. */
#ifdef __cplusplus
extern "C"
#endif
long long AdmissionUmdSlowWaitBegin(void) {
  LARGE_INTEGER now = {};
  if (!AdmissionUmdMeasureEnabled()) return 0;
  (void)QueryPerformanceCounter(&now);
  return now.QuadPart;
}
#ifdef __cplusplus
extern "C"
#endif
void AdmissionUmdSlowWaitEnd(void *opaque, unsigned kind, unsigned site,
                                        unsigned long long token, long long start) {
  auto *device = static_cast<ADMISSION_UMD_DEVICE *>(opaque);
  if (!start || !device) return;
  LARGE_INTEGER now = {};
  (void)QueryPerformanceCounter(&now);
  const UINT us = qpc_us(now.QuadPart - start);
  if (us < 1000u) return;
  UINT values[10] = {kind, site, 0u, 0u, us, (UINT)token};
  if (token) {
    AcquireSRWLockShared(&device->ScreenBufferLock);
    const auto *slot = find_slot(device, token);
    if (slot) {
      values[2] = (UINT)slot->ClassId;
      values[3] = (UINT)(slot->Bytes >> 10);
      const char *label = slot->NativeBo && device->NativeBoLabel
          ? device->NativeBoLabel(slot->NativeBo) : NULL;
      for (UINT i = 0u; label && label[i] && i < 16u; ++i)
        values[6u + i / 4u] |= (UINT)(BYTE)label[i] << (i % 4u * 8u);
    }
    ReleaseSRWLockShared(&device->ScreenBufferLock);
  }
  AdmissionUmdDiagnostic("measure-slow-buffer-wait", S_OK, values, ARRAYSIZE(values));
}

/* The record of a pfnLockCb or pfnLock2Cb (agx_win32_wait.h). The slot stays the
 * caller's: its Transition is set, or it is in the submission being built. A heap
 * outside our buffers has neither a device nor a slot here: NULL. */
#ifdef __cplusplus
extern "C" {
#endif
struct AgxUmdLockRecord AgxUmdLockRecords[AGX_UMD_LOCK_RECORDS];
#ifdef __cplusplus
}
#endif
static unsigned long long lock_completed(const ADMISSION_UMD_DEVICE *device) {
  return device->RenderFenceAddress ? *device->RenderFenceAddress
                                    : (unsigned long long)device->RenderCompletedFence;
}
#ifdef __cplusplus
extern "C"
#endif
void AdmissionUmdLockBegin(struct AgxUmdLockRecord *record, const void *opaque,
                           const void *buffer, unsigned site, unsigned allocation, unsigned flags) {
  static volatile LONG sequence;
  auto *device = static_cast<const ADMISSION_UMD_DEVICE *>(opaque);
  auto *slot = static_cast<const ADMISSION_UMD_SCREEN_BUFFER *>(buffer);
  LARGE_INTEGER now = {};
  record->Magic = AGX_UMD_LOCK_MAGIC;
  record->State = AgxUmdLockInKernel;
  record->Sequence = (unsigned)InterlockedIncrement(&sequence);
  record->Thread = GetCurrentThreadId();
  record->Site = site;
  record->Allocation = allocation;
  record->LockFlags = flags;
  record->ClassId = record->Buffer = record->Holder = 0u;
  record->Token = record->Bytes = record->LastUse = 0u;
  record->Submitted = record->Completed = record->PagingPending = record->PagingDone = 0u;
  if (slot) {
    record->ClassId = (unsigned)slot->ClassId;
    record->Buffer = (slot->Resident ? AgxUmdLockResident : 0u) | (slot->Mapped ? AgxUmdLockMapped : 0u) |
        (slot->SystemDirect ? AgxUmdLockSystemDirect : 0u) | (slot->Direct ? AgxUmdLockDirect : 0u) |
        (slot->GpuWritten ? AgxUmdLockGpuWritten : 0u) | (slot->SubmissionHolds ? AgxUmdLockSubmitted : 0u) |
        (slot->Borrowed ? AgxUmdLockBorrowed : 0u) | (slot->NativeBo ? AgxUmdLockComplete : 0u);
    record->Token = slot->Token;
    record->Bytes = slot->Bytes;
    record->LastUse = slot->LastUseFence;
  }
  if (device) {
    record->Submitted = device->NextRenderFence;
    record->Completed = lock_completed(device);
    record->PagingPending = (unsigned long long)device->PagingDeferPending;
    record->PagingDone = (unsigned long long)device->PagingDeferDone;
    if (device->OwnerLock) record->Holder = (UINT)(ULONG_PTR)device->OwnerLock->OwningThread;
  }
  record->Ticks = 0;
  record->Result = 0;
  record->Entry = -1;
  record->OtherCount = AdmissionUmdKernelOthers(record->Others, AGX_UMD_LOCK_OTHERS);
  for (unsigned i = record->OtherCount; i < AGX_UMD_LOCK_OTHERS; ++i) record->Others[i] = {};
  (void)QueryPerformanceCounter(&now);
  record->Start = now.QuadPart;
  for (unsigned i = 0u; i < AGX_UMD_LOCK_RECORDS && record->Entry < 0; ++i) {
    const unsigned at = (record->Sequence + i) % AGX_UMD_LOCK_RECORDS;
    volatile LONG *state = &AgxUmdLockRecords[at].State;
    const LONG was = *state;
    if (was != AgxUmdLockInKernel &&
        InterlockedCompareExchange(state, AgxUmdLockInKernel, was) == was) record->Entry = (int)at;
  }
  if (record->Entry >= 0) AgxUmdLockRecords[record->Entry] = *record;
}
#ifdef __cplusplus
extern "C"
#endif
void AdmissionUmdLockEnd(struct AgxUmdLockRecord *record, const void *opaque, long result) {
  auto *device = static_cast<const ADMISSION_UMD_DEVICE *>(opaque);
  LARGE_INTEGER now = {};
  (void)QueryPerformanceCounter(&now);
  record->Ticks = now.QuadPart - record->Start;
  record->Result = (int)result;
  record->State = AgxUmdLockReturned;
  if (record->Entry >= 0) {
    struct AgxUmdLockRecord *entry = &AgxUmdLockRecords[record->Entry];
    entry->Ticks = record->Ticks;
    entry->Result = record->Result;
    (void)InterlockedExchange(&entry->State, AgxUmdLockReturned);
  }
  const UINT us = qpc_us(record->Ticks);
  if (us <= 1000000u) return;
  /* what stood at the start: the five longest of the other threads */
  UINT values[17u + 5u * 3u] = {record->Site, us, record->Sequence, record->Allocation, record->LockFlags,
      record->ClassId, record->Buffer, (UINT)record->Token, (UINT)(record->Bytes >> 10),
      (UINT)record->LastUse, (UINT)record->Submitted, (UINT)record->Completed,
      (UINT)record->PagingPending, (UINT)record->PagingDone, (UINT)result, record->OtherCount};
  for (UINT i = 0u; i < 5u && i < record->OtherCount; ++i) {
    values[16u + 3u * i] = record->Others[i].Thread;
    values[17u + 3u * i] = record->Others[i].Site;
    values[18u + 3u * i] = record->Others[i].Ms;
  }
  values[31] = record->Holder;
  AdmissionUmdDiagnostic("measure-lock-stall-wait", (HRESULT)result, values, ARRAYSIZE(values));
  /* and at the end: {sequence, render fences submitted, completed, paging
   * fences pending, done, count, then thread, site, ms of each} */
  struct AgxUmdKernelOther others[AGX_UMD_LOCK_OTHERS];
  const unsigned count = AdmissionUmdKernelOthers(others, AGX_UMD_LOCK_OTHERS);
  UINT end[6u + AGX_UMD_LOCK_OTHERS * 3u] = {record->Sequence, 0u, 0u, 0u, 0u, count};
  if (device) {
    end[1] = (UINT)device->NextRenderFence;
    end[2] = (UINT)lock_completed(device);
    end[3] = (UINT)device->PagingDeferPending;
    end[4] = (UINT)device->PagingDeferDone;
  }
  for (UINT i = 0u; i < AGX_UMD_LOCK_OTHERS && i < count; ++i) {
    end[6u + 3u * i] = others[i].Thread;
    end[7u + 3u * i] = others[i].Site;
    end[8u + 3u * i] = others[i].Ms;
  }
  AdmissionUmdDiagnostic("measure-lock-stall-end-wait", (HRESULT)result, end, ARRAYSIZE(end));
}

#ifdef __cplusplus
extern "C"
#endif
int AdmissionUmdWaitOutside(void *opaque, int leave) {
  auto *device = static_cast<ADMISSION_UMD_DEVICE *>(opaque);
  return device && device->WaitOutside ? device->WaitOutside(leave) : 0;
}

/* DEFER-MAP: the paging queue reached fence. Closes every deferred map at or
 * below it. Receipt measure-paging-defer: site (1-7 as wait_paging_at: a
 * later paging wait covered the maps; 16 + ADMISSION_UMD_SETTLE_*: a use
 * asked for them), maps closed, us waited (0 when the fence was already
 * reached), fence; then totals: maps deferred, CPU waits, us waited; then
 * the level (1 or 2), MakeResident fences closed and their total. */
static void paging_defer_reached(ADMISSION_UMD_DEVICE *device, uint64_t fence,
                                 UINT site, bool waited, LONGLONG ticks) {
  paging_mark(&device->PagingDeferDone, fence);
  if (fence < (uint64_t)InterlockedCompareExchange64(&device->PagingDeferPending, 0, 0)) return;
  const LONG closed = InterlockedExchange(&device->PagingDeferOpen, 0);
  const LONG residency = InterlockedExchange(&device->ResidencyDeferOpen, 0);
  if (!closed && !residency) return;
  const UINT us = waited ? qpc_us(ticks) : 0u;
  const LONG waits = waited ? InterlockedIncrement(&device->PagingDeferWaits)
                            : device->PagingDeferWaits;
  const LONG64 total = InterlockedAdd64(&device->PagingDeferWaitMicros, (LONG64)us);
  UINT values[10] = {site, (UINT)closed, us, (UINT)fence,
      (UINT)device->PagingDeferTotal, (UINT)waits, (UINT)total,
      device->PagingDefer, (UINT)residency, (UINT)device->ResidencyDeferTotal};
  AdmissionUmdDiagnostic("measure-paging-defer", S_OK, values, ARRAYSIZE(values));
}

static int wait_paging_at(ADMISSION_UMD_DEVICE *device, uint64_t fence,
                          UINT site, uint64_t token) {
  LARGE_INTEGER defer_start = {}, defer_end = {};
  const bool deferred = device && device->PagingDefer;
  if (deferred) (void)QueryPerformanceCounter(&defer_start);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER phase_start;
  (void)QueryPerformanceCounter(&phase_start);
#endif
  const long long slow_start = AdmissionUmdSlowWaitBegin();
  /* Only for a named buffer: its creation or CPU map. A trim, a release or a
   * destruction (token 0) keeps the lock, it is in the middle of a change. */
  if (token) (void)AdmissionUmdWaitOutside(device, 1);
  int ok=wait_object(device, device ? device->PagingSyncObject : 0, fence);
  AdmissionUmdSlowWaitEnd(device, AgxSlowWaitPaging, site, token, slow_start);
  if (token) (void)AdmissionUmdWaitOutside(device, 0);
  if (deferred && ok) {
    (void)QueryPerformanceCounter(&defer_end);
    paging_defer_reached(device, fence, site, true,
                         defer_end.QuadPart - defer_start.QuadPart);
  }
  va_record(device,7u,0,0,0,fence,ok ? S_OK : E_FAIL);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  ULONGLONG shape=0;
  if(device && token) {
    AcquireSRWLockShared(&device->ScreenBufferLock);
    auto *slot=find_slot(device,token);
    if(slot)
      shape=(slot->Bytes>>10) | ((ULONGLONG)slot->ClassId<<32) |
          ((ULONGLONG)slot->Borrowed<<40) | ((ULONGLONG)slot->SystemDirect<<41) |
          ((ULONGLONG)slot->Direct<<42) | ((ULONGLONG)(slot->PrivateStaging!=NULL)<<43) |
          ((ULONGLONG)slot->Flags<<48);
    ReleaseSRWLockShared(&device->ScreenBufferLock);
  }
  measure_g4_phase(2u,phase_start,site,shape,ok ? S_OK : E_FAIL);
#else
  (void)site;(void)token;
#endif
  return ok;
}

/* DEFER-MAP: every map (level 2: and MakeResident) deferred so far is
 * complete, or the device is terminal and 0 is returned. Called before anything that uses a GPU VA, its
 * page tables or the mapped allocation: submissions (also the CPU-only
 * touch), copy escapes, CPU maps of canonical storage, trims, VA frees and
 * buffer destruction. One mark for the whole device, not one per buffer: a
 * submission needs no complete reference list for the ordering to hold. The
 * paging queue completes in order, so its highest fence covers the rest.
 * Token: the buffer that asks, for the receipt; 0: none in particular. */
static int settle_paging(ADMISSION_UMD_DEVICE *device, UINT reason, uint64_t token) {
  if (!device || !device->PagingDefer ||
      (reason == ADMISSION_UMD_SETTLE_RESTORE && device->PagingDefer < 2u)) return 1;
  const uint64_t pending =
      (uint64_t)InterlockedCompareExchange64(&device->PagingDeferPending, 0, 0);
  if (pending <= (uint64_t)InterlockedCompareExchange64(&device->PagingDeferDone, 0, 0))
    return 1;
  if (device->DrawTerminal) return 0;
#if defined(_WIN64)
  if (device->PagingFenceAddress &&
      (((ULONG_PTR)device->PagingFenceAddress & 7u) == 0u)) {
    const uint64_t completed = (uint64_t)ReadAcquire64(
        (const volatile LONG64 *)device->PagingFenceAddress);
    if (completed != UINT64_MAX && completed >= pending) {
      paging_defer_reached(device, pending, 16u + reason, false, 0);
      return 1;
    }
  }
#endif
  if (wait_paging_at(device, pending, 16u + reason, token)) return 1;
  /* The maps were accepted; their completion is unknown. Same terminal state
   * as a failed wait at the bind, reached at the first use instead. */
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  device->DrawTerminal = TRUE;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  device->GpuvaFailure = E_FAIL;
  UINT values[3] = {16u + reason, (UINT)pending, (UINT)device->PagingDeferOpen};
  AdmissionUmdDiagnostic("reject-paging-defer", E_FAIL, values, ARRAYSIZE(values));
  return 0;
}
#ifdef __cplusplus
extern "C"
#endif
int AdmissionUmdGpuvaSettlePaging(ADMISSION_UMD_DEVICE *device, UINT reason) {
  return settle_paging(device, reason, 0u);
}

/* DEFER-MAP: whether a paging fence of this buffer may stay pending. Only a
 * private buffer: a borrowed, direct or shareable one can be used by another
 * device or by a present, neither of which passes the settle points. Nor a
 * spare: its own thread waits outside the lock, while a pending fence would
 * make the next submission wait for it. */
static bool defer_allowed(ADMISSION_UMD_DEVICE *device, uint64_t token, uint64_t fence) {
  if (!device->PagingDefer || !token || !fence || fence >= (uint64_t)INT64_MAX ||
      device->DrawTerminal || AdmissionUmdWaitOutside(device, -1)) return false;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const auto *slot = find_slot(device, token);
  const bool own = slot && slot->Resident && !slot->Borrowed && !slot->Direct &&
      !(slot->Flags & AppleAgxWin32BufferShareable);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return own;
}

static bool defer_map(ADMISSION_UMD_DEVICE *device, uint64_t token, uint64_t fence) {
  if (!defer_allowed(device, token, fence)) return false;
  (void)InterlockedIncrement(&device->PagingDeferTotal);
  (void)InterlockedIncrement(&device->PagingDeferOpen);
  paging_mark(&device->PagingDeferPending, fence);
  return true;
}

/* Level 2: the slot is already marked Resident (it owns the reference), so
 * the fence is recorded here, before the map is even tried: whatever the map
 * returns, the next use, trim, free or destruction finds it pending. */
static bool defer_residency(ADMISSION_UMD_DEVICE *device, uint64_t token,
                            uint64_t fence) {
  if (device->PagingDefer < 2u || !defer_allowed(device, token, fence)) return false;
  (void)InterlockedIncrement(&device->ResidencyDeferTotal);
  (void)InterlockedIncrement(&device->ResidencyDeferOpen);
  paging_mark(&device->PagingDeferPending, fence);
  return true;
}

static int wait_paging(void *context, uint64_t fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  /* Called by the winsys after map_va (bind) or make_resident (submit). */
  uint64_t token = device ? device->PagingWaitToken : 0;
  if (device) {
    const uint64_t mapped = device->PagingDeferToken;
    device->PagingWaitToken = 0;
    device->PagingDeferToken = 0;
    if (mapped && mapped == token && defer_map(device, token, fence)) return 1;
  }
  LARGE_INTEGER start = {}, end = {};
  (void)QueryPerformanceCounter(&start);
  const int ok = wait_paging_at(device, fence, token ? 1u : 5u, token);
  (void)QueryPerformanceCounter(&end);
  if (qpc_at_least_10ms(end.QuadPart - start.QuadPart)) { /* RC85, see qpc_us */
    UINT values[3] = {qpc_us(end.QuadPart - start.QuadPart), token ? 1u : 5u, (UINT)fence};
    AdmissionUmdDiagnostic("measure-gpuva-paging-wait", ok ? S_OK : E_FAIL, values, ARRAYSIZE(values));
  }
  return ok;
}

/* EXP1016 measurement only: DWM CPU read cost of staging inspection versus
 * copy-escape latency, aggregated and emitted every 128 samples. */
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
static volatile LONG64 exp1016_stats[9]; /* hash, escape, EXP1019 second hash: calls/bytes/ticks */
static void exp1016_note(UINT kind, ULONGLONG bytes, LONGLONG start) {
  LARGE_INTEGER end, frequency;
  if(!frame_process_is_dwm()) return;
  (void)QueryPerformanceCounter(&end);
  LONG64 calls=InterlockedIncrement64(&exp1016_stats[kind*3u]);
  InterlockedAdd64(&exp1016_stats[kind*3u+1u],(LONG64)bytes);
  InterlockedAdd64(&exp1016_stats[kind*3u+2u],end.QuadPart-start);
  if(calls%128) return;
  (void)QueryPerformanceFrequency(&frequency);
  UINT values[7];
  values[0]=kind;values[1]=(UINT)calls;
  values[2]=(UINT)(exp1016_stats[kind*3u+1u]>>10);
  values[3]=(UINT)exp1016_stats[kind*3u+2u];
  values[4]=(UINT)((ULONGLONG)exp1016_stats[kind*3u+2u]>>32);
  values[5]=(UINT)frequency.QuadPart;values[6]=0u;
  AdmissionUmdDiagnostic("measure-staging-cost",S_OK,values,ARRAYSIZE(values));
}
static LONGLONG exp1016_now(void) {
  LARGE_INTEGER now; (void)QueryPerformanceCounter(&now); return now.QuadPart;
}
#define EXP1016_START(name) LONGLONG name=exp1016_now()
#define EXP1016_NOTE(kind,bytes,name) exp1016_note((kind),(bytes),(name))
#else
#define EXP1016_START(name) do {} while(0)
#define EXP1016_NOTE(kind,bytes,name) do {} while(0)
#endif

/* RC64 (EXP1985): which slots still pay copy escapes, per Execute. The
 * wait profile gives only the site total (draw.copy_escape 29-37 ms). */
static UINT copy_escape_size_class(ULONGLONG bytes) {
  return bytes <= 65536ULL ? 0u : bytes <= ADMISSION_UMD_NATIVE_SMALL_SLICE ? 1u :
         bytes <= ADMISSION_UMD_NATIVE_SLICE_LIMIT ? 2u : 3u;
}
static void copy_escape_account(ADMISSION_UMD_DEVICE *device, UINT operation,
                                ULONGLONG ticks) {
  static volatile LONG64 frequency;
  LONG64 hz = frequency;
  if (!hz) {
    LARGE_INTEGER value = {};
    (void)QueryPerformanceFrequency(&value);
    hz = value.QuadPart > 0 ? value.QuadPart : 1;
    frequency = hz;
  }
  const UINT index = device->CopyEscapeClass && device->CopyEscapeClass <= 4u &&
      operation <= APPLE_AGX_G3_COPY_DOWNLOAD ?
      operation * 4u + device->CopyEscapeClass - 1u : 12u;
  if (device->CopyEscapeCount[index] != ~0u) ++device->CopyEscapeCount[index];
  device->CopyEscapeMicros[index] += ticks / (ULONGLONG)hz * 1000000ULL +
      ticks % (ULONGLONG)hz * 1000000ULL / (ULONGLONG)hz;
}

/* RC68 receipt: which escapes carried the no-reference proof, ran beside
 * this device's own job, or waited for a job (and how long those took). */
static void copy_escape_gate_account(ADMISSION_UMD_DEVICE *device, UINT operation,
    UINT proof, UINT outcome, ULONGLONG ticks) {
  if (operation > APPLE_AGX_G3_COPY_DOWNLOAD) return;
  UINT *gate = device->CopyEscapeGate[operation];
  if (proof && gate[0] != ~0u) ++gate[0];
  if ((outcome & APPLE_AGX_G3_COPY_RESULT_OVERLAPPED) && gate[1] != ~0u) ++gate[1];
  if (outcome & APPLE_AGX_G3_COPY_RESULT_WAITED) {
    if (gate[2] != ~0u) ++gate[2];
    LARGE_INTEGER value = {};
    (void)QueryPerformanceFrequency(&value);
    const ULONGLONG hz = value.QuadPart > 0 ? (ULONGLONG)value.QuadPart : 1ULL;
    device->CopyEscapeGateWaitMicros[operation] += ticks / hz * 1000000ULL +
        ticks % hz * 1000000ULL / hz;
  }
}

/* An escape may wait 3 s in the kernel, whether it then copies or answers
 * busy. One budget covers a whole transfer call, however many slots and
 * escapes it has: once this much time went into waiting, the rest of the call
 * asks without a kernel wait. Then the first busy answer ends a copy that may
 * fail (CopyMayMiss: a presentation upload, a poll). Any other copy asks
 * again for the grace: the kernel's paging is often busy for a moment, and
 * that must not cost the device. A kernel that stays busy so costs a call the
 * budget, one kernel wait and one grace. */
#define ADMISSION_UMD_COPY_BUSY_BUDGET_MS 4000u
#define ADMISSION_UMD_COPY_BUSY_GRACE_MS 250u
/* An escape that took this long waited; a shorter one is work, not counted. */
#define ADMISSION_UMD_COPY_BUSY_WAITED_MS 100u
/* A kernel that answers busy without waiting must not be polled forever. */
#define ADMISSION_UMD_COPY_BUSY_ATTEMPTS 4u

/* APPLE_AGX_COPY_BUSY_RETRY=0: a busy kernel fails the copy at once, as
 * before. */
static UINT copy_busy_request(void) {
  static volatile LONG mode; /* 0 unread, 1 on, 2 off */
  LONG value = mode;
  if (!value) {
    char option[2] = {};
    value = GetEnvironmentVariableA("APPLE_AGX_COPY_BUSY_RETRY", option,
                sizeof(option)) == 1u && option[0] == '0' ? 2 : 1;
    mode = value;
  }
  return value == 1 ? APPLE_AGX_G3_COPY_FLAG_BUSY_ANSWER : 0u;
}

/* step 1 answered after a retry, 2 budget used up, 3 a download failed on it
 * (the map or the submission fails), 4 presentation upload kept for later,
 * 5 that upload done. The first 64 per process; the totals go out with
 * measure-copy-busy-total at device destruction. */
static void copy_busy_receipt(ADMISSION_UMD_DEVICE *device, UINT step,
                              HRESULT result, UINT operation, uint64_t va,
                              UINT attempts) {
  static volatile LONG reported;
  if (InterlockedIncrement(&reported) > 64) return;
  UINT values[7] = {step, operation, (UINT)va, (UINT)(va >> 32), attempts,
      device->CopyBusyRetries, device->CopyBusyMissed};
  AdmissionUmdDiagnostic("measure-copy-busy", result, values, ARRAYSIZE(values));
}

static int copy_escape(ADMISSION_UMD_DEVICE *device,
                        APPLE_AGX_G3_COPY_REQUEST *payload) {
  D3DDDICB_ESCAPE request={};
  if(!device->Adapter || device->Adapter->Magic!=ADMISSION_UMD_ADAPTER_MAGIC ||
     !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
     !device->KernelContext || !device->KernelCallbacks->pfnEscapeCb) return 0;
  /* DEFER-MAP: the KMD copies through this VA's page tables. */
  if(!AdmissionUmdGpuvaSettlePaging(device,ADMISSION_UMD_SETTLE_COPY)) return 0;
  request.hDevice=device->RuntimeDevice.handle;
  request.hContext=device->KernelContext;
  /* This buffered ABI accesses host-mapped RAM and logical metadata. KMD
   * enforces allocation/job/paging safety itself; do not ask Windows to idle
   * the whole GPU before each 64-KiB CPU transfer. */
  request.Flags.Value=0;
  request.pPrivateDriverData=payload;request.PrivateDriverDataSize=sizeof(*payload);
  /* RC68: Reserved carries the no-reference proof in and the job-gate
   * outcome out (success only); restore the proof for the next escape of
   * this transfer, which reuses the request. */
  const UINT proof = payload->Reserved & APPLE_AGX_G3_COPY_FLAG_UNREFERENCED;
  UINT ask = proof | copy_busy_request();
  if (ask != proof && (device->CopyNoWait ||
      device->CopyBusySpent >= ADMISSION_UMD_COPY_BUSY_BUDGET_MS))
    ask |= APPLE_AGX_G3_COPY_FLAG_NOWAIT;
  device->CopyBusy = FALSE;
  payload->Reserved = ask;
  EXP1016_START(escape_start);
  LARGE_INTEGER class_start = {}, class_end = {};
  ULONGLONG asked = GetTickCount64();
  (void)QueryPerformanceCounter(&class_start);
  unsigned wait_pfnEscapeCb_2=AdmissionUmdWaitBegin(AgxWaitCopyEscape);
  HRESULT status = device->KernelCallbacks->pfnEscapeCb(
      device->Adapter->RuntimeAdapter.handle,&request);
  if (FAILED(status) && (ask & APPLE_AGX_G3_COPY_FLAG_NOWAIT)) {
    ask &= ~APPLE_AGX_G3_COPY_FLAG_NOWAIT; /* an older kernel */
    payload->Reserved = ask;
    status = device->KernelCallbacks->pfnEscapeCb(
        device->Adapter->RuntimeAdapter.handle,&request);
  }
  UINT attempts = 1u;
  ULONGLONG grace = 0ULL;
  while (SUCCEEDED(status) && (payload->Reserved & APPLE_AGX_G3_COPY_RESULT_BUSY)) {
    const ULONGLONG answered = GetTickCount64();
    device->CopyBusySpent += answered - asked;
    asked = answered;
    if (attempts >= ADMISSION_UMD_COPY_BUSY_ATTEMPTS || device->CopyNoWait ||
        (ask & APPLE_AGX_G3_COPY_FLAG_NOWAIT) ||
        device->CopyBusySpent >= ADMISSION_UMD_COPY_BUSY_BUDGET_MS) {
      if (device->CopyNoWait || device->CopyMayMiss ||
          (grace && answered >= grace)) {
        device->CopyBusy = TRUE;
        status = DXGI_ERROR_DEVICE_HUNG;
        break;
      }
      if (!grace) {
        grace = answered + ADMISSION_UMD_COPY_BUSY_GRACE_MS;
        ++device->CopyBusyRetries;
      }
      ask |= APPLE_AGX_G3_COPY_FLAG_NOWAIT;
      Sleep(1u);
    } else {
      ++device->CopyBusyRetries;
    }
    ++attempts;
    payload->Reserved = ask;
    status = device->KernelCallbacks->pfnEscapeCb(
        device->Adapter->RuntimeAdapter.handle,&request);
    if (FAILED(status) && grace) {
      /* An older kernel that refuses the bit was busy a moment ago. A plain
       * failure would count against the allocation and drop its content. */
      device->CopyBusy = TRUE;
      status = DXGI_ERROR_DEVICE_HUNG;
    }
  }
  const ULONGLONG last = GetTickCount64() - asked;
  if (last >= ADMISSION_UMD_COPY_BUSY_WAITED_MS) device->CopyBusySpent += last;
  AdmissionUmdWaitEnd(wait_pfnEscapeCb_2);
  if (!device->CopyNoWait && (attempts > 1u || device->CopyBusy))
    copy_busy_receipt(device, device->CopyBusy ? 2u : 1u, status,
                      payload->Operation, payload->GpuVa, attempts);
  (void)QueryPerformanceCounter(&class_end);
  copy_escape_account(device, payload->Operation,
                      (ULONGLONG)(class_end.QuadPart - class_start.QuadPart));
  copy_escape_gate_account(device, payload->Operation, proof,
                           SUCCEEDED(status) ? payload->Reserved : 0u,
                           (ULONGLONG)(class_end.QuadPart - class_start.QuadPart));
  payload->Reserved = proof;
  EXP1016_NOTE(1u,payload->TransferBytes,escape_start);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (FAILED(status) && frame_process_is_dwm()) {
    static volatile LONG failures;
    if (InterlockedIncrement(&failures) <= 16) {
      UINT values[7] = {(UINT)payload->Allocation, (UINT)payload->GpuVa,
          (UINT)(payload->GpuVa >> 32), payload->Operation,
          (UINT)(ULONG_PTR)device->KernelContext,
          (UINT)((ULONGLONG)(ULONG_PTR)device->KernelContext >> 32),
          (UINT)payload->TransferBytes};
      AdmissionUmdDiagnostic("reject-copy-escape", status, values,
                             ARRAYSIZE(values));
    }
  }
#endif
  device->GpuvaFailure = FAILED(status) ? status : S_OK;
  return SUCCEEDED(status);
}

/* EXP1083: EXP1081 DWM hashed 31 GB of staging (1.28 ms per submission
 * check) to learn that mapped slots were unchanged. A write-watched private
 * staging copy with no page written since it was last proven equal to the
 * canonical copy is unchanged without reading it. */
static bool staging_watched(const ADMISSION_UMD_SCREEN_BUFFER *slot,
                            const BYTE *address) {
  return slot->WriteWatch && address && address==slot->PrivateStaging;
}
static bool staging_written(const ADMISSION_UMD_SCREEN_BUFFER *slot,
                            const BYTE *address) {
  PVOID page=NULL; ULONG_PTR count=1; ULONG granularity=0;
  if(!staging_watched(slot,address)) return true;
  if(GetWriteWatch(0,(PVOID)address,(SIZE_T)slot->Bytes,&page,&count,
                   &granularity)!=0) return true;
  return count!=0;
}
/* Call once the staging copy equals the canonical copy (Sync recorded). */
static void staging_clean(const ADMISSION_UMD_SCREEN_BUFFER *slot,BYTE *address) {
  if(staging_watched(slot,address))
    (void)ResetWriteWatch(address,(SIZE_T)slot->Bytes);
}

/* The GPU is done with the buffer whose last submission has this fence. Only the
 * wait: a pending completion with its downloads stays where it was. */
int AdmissionUmdGpuvaWaitLastUse(ADMISSION_UMD_DEVICE *device, uint64_t fence) {
  return !fence || wait_object(device, device->RenderSyncObject, fence);
}

/* The temporary lock of a staging copy, *two: with pfnLock2Cb (umd_lock2.h).
 * A shared copy has other devices. While one of them holds it the one way,
 * Windows refuses the other: then the lock is tried that way. */
static HRESULT staging_lock(ADMISSION_UMD_DEVICE *device,
                            const ADMISSION_UMD_SCREEN_BUFFER *slot, UINT site,
                            D3DDDICB_LOCK *lock, bool *two) {
  const int way=AdmissionUmdScreenLock2Way(device,slot);
  *two=false;
  if(way==ADMISSION_UMD_LOCK2_WAY_WAIT &&
     !AdmissionUmdGpuvaWaitLastUse(device,slot->LastUseFence)) return E_FAIL;
  if(way!=ADMISSION_UMD_LOCK2_WAY_OLD && AdmissionUmdScreenLock2(device,slot,site,lock)) {
    *two=true;return S_OK;
  }
  struct AgxUmdLockRecord record;
  AdmissionUmdLockBegin(&record,device,slot,site,lock->hAllocation,lock->Flags.Value);
  HRESULT hr=device->KernelCallbacks->pfnLockCb(device->RuntimeDevice.handle,lock);
  AdmissionUmdLockEnd(&record,device,hr);
  if(FAILED(hr) && way==ADMISSION_UMD_LOCK2_WAY_OLD &&
     AdmissionUmdScreenLock2Shared(device,slot,site,slot->LastUseFence,lock)) {
    *two=true;return S_OK;
  }
  return hr;
}

/* Returns 1 when the staging copy still equals the canonical allocation
 * (unchanged since the last upload/download), 0 when an upload is needed,
 * and -1 when the staging copy could not be inspected safely. */
static int staging_unchanged(ADMISSION_UMD_DEVICE *device,
                             ADMISSION_UMD_SCREEN_BUFFER *slot) {
  if(!slot->Sync.Valid || (slot->Borrowed && slot->Mapped)) return 0;
  BYTE *address=(BYTE *)slot->LockedBase;
  if(!slot->Mapped && slot->PrivateStaging) address=slot->PrivateStaging;
  if(!staging_written(slot,address)) return 1;
  bool temporary=!slot->Mapped && !slot->PrivateStaging, locked=false, two=false;
  if(temporary) {
    D3DDDICB_LOCK lock={};lock.hAllocation=slot->StagingAllocation;
    lock.Flags.LockEntire=1;lock.Flags.ReadOnly=1;
    unsigned wait_pfnLockCb_1=AdmissionUmdWaitBegin(AgxWaitLockHash);
    HRESULT hr=staging_lock(device,slot,AgxWaitLockHash,&lock,&two);
    AdmissionUmdWaitEnd(wait_pfnLockCb_1);
    locked=SUCCEEDED(hr);
    if (locked) AdmissionUmdScreenCpuAccessEvent(device, slot->Token, AdmissionCpuLock);
    if(!locked) return 0;
    if(lock.hAllocation!=slot->StagingAllocation) {device->DrawTerminal=TRUE;address=NULL;}
    else address=(BYTE *)lock.pData;
  }
  EXP1016_START(hash_start);
  int unchanged=address &&
      !AdmissionUmdStagingUploadNeeded(&slot->Sync,
          AdmissionUmdStagingHash(address,slot->Bytes),slot->Bytes);
  if(address) EXP1016_NOTE(0u,slot->Bytes,hash_start);
  if(unchanged) staging_clean(slot,address);
  if(locked) {
    if(FAILED(AdmissionUmdScreenUnlock(device,slot->StagingAllocation,two))) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      slot->LockedBase=address;slot->Mapped=TRUE;slot->Lock2Held=two;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      device->DrawTerminal=TRUE;return -1;
    }
    AdmissionUmdScreenCpuAccessEvent(device, slot->Token, AdmissionCpuUnlock);
  }
  return device->DrawTerminal ? -1 : unchanged;
}

static int signal_render(ADMISSION_UMD_DEVICE *device,uint64_t next);

/* EXP1003: VidMm populates the PTEs of a MakeResident'ed mapping only when
 * the device is next scheduled (EXP1001 leaf ring: the mapping's last update
 * stayed the invalid one written at Map time). A CPU-time copy into a slot
 * before its first scheduled use therefore reads unpopulated PTEs. An empty
 * touch submission makes VidSch schedule the device first; the KMD completes
 * it on its CPU queue without GPU work. */
static int touch_device(ADMISSION_UMD_DEVICE *device,uint64_t va) {
  APPLE_AGX_G4_TOUCH touch={APPLE_AGX_G4_TOUCH_MAGIC,(unsigned)sizeof(touch)};
  D3DDDICB_SUBMITCOMMAND request={};
  if(!device || device->DrawTerminal || !va ||
     !device->KernelContext || !device->RenderSyncObject ||
     !device->KernelCallbacks ||
     !device->KernelCallbacks->pfnSubmitCommandCb ||
     !device->KernelCallbacks->pfnSignalSynchronizationObjectFromGpu2Cb ||
     device->NextRenderFence>UINT64_MAX-2) return 0;
  if(!AdmissionUmdGpuvaSettlePaging(device,ADMISSION_UMD_SETTLE_TOUCH)) return 0;
  request.Commands=va;request.CommandLength=sizeof(uint32_t);
  request.BroadcastContextCount=1;request.BroadcastContext[0]=device->KernelContext;
  request.pPrivateDriverData=&touch;request.PrivateDriverDataSize=sizeof(touch);
  request.RenderCBSequence=(UINT)InterlockedIncrement(&device->RenderCbSequence);
  unsigned wait_pfnSubmitCommandCb_1=AdmissionUmdWaitBegin(AgxWaitSubmit);
  HRESULT hr=device->KernelCallbacks->pfnSubmitCommandCb(
      device->RuntimeDevice.handle,&request);
  AdmissionUmdWaitEnd(wait_pfnSubmitCommandCb_1);
  uint64_t next=device->NextRenderFence+1;
  int ok=SUCCEEDED(hr) && signal_render(device,next) &&
      wait_object(device,device->RenderSyncObject,next);
  if(ok) device->NextRenderFence=next;
  else {
    device->GpuvaFailure=FAILED(hr) ? hr : E_FAIL;
    /* The CPU-only packet still owns scheduler work after acceptance. A
     * failed signal/wait cannot authorize releasing its held allocations or
     * reusing the fence sequence. Submit propagates this as retained work. */
    if(SUCCEEDED(hr)) device->DrawTerminal=TRUE;
  }
  UINT values[2]={(UINT)va,(UINT)ok};
  AdmissionUmdDiagnostic("measure-touch",ok ? hr : device->GpuvaFailure,
      values,ARRAYSIZE(values));
  return ok;
}

/* EXP1006: the failing mappings keep the invalid entries written at Map time
 * (EXP1001/EXP1004 leaf rings) although the allocation is resident. Mapping
 * the same allocation at the same VA again makes VidMm rewrite the range from
 * the allocation's current placement. */
static int map_canonical_as(ADMISSION_UMD_DEVICE *device,
                            const ADMISSION_UMD_SCREEN_BUFFER *slot,
                            D3DKMT_HANDLE allocation) {
  D3DDDI_MAPGPUVIRTUALADDRESS request={};
  if(!slot->CanonicalGpuVa || !allocation || !slot->Bytes ||
     !device->KernelCallbacks->pfnMapGpuVirtualAddressCb) return 0;
  request.hPagingQueue=device->PagingQueue;
  request.BaseAddress=slot->CanonicalGpuVa;
  request.hAllocation=allocation;
  request.OffsetInPages=0;
  request.SizeInPages=((slot->Bytes+0xffffULL)&~0xffffULL)>>12;
  request.Protection.Write=(slot->Flags & AppleAgxWin32BufferGpuWrite)!=0;
  request.Protection.Execute=slot->ClassId==AgxWin32BufferClassShader;
  unsigned wait_pfnMapGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitMapGpuVa);
  HRESULT hr=device->KernelCallbacks->pfnMapGpuVirtualAddressCb(
      device->RuntimeDevice.handle,&request);
  AdmissionUmdWaitEnd(wait_pfnMapGpuVirtualAddressCb);
  va_record(device,2u,slot->Token,request.hAllocation,request.BaseAddress,
            request.SizeInPages<<12,hr);
  int ok=(SUCCEEDED(hr) || hr==E_PENDING) &&
      request.VirtualAddress==slot->CanonicalGpuVa &&
      (hr!=E_PENDING || (request.PagingFenceValue &&
                         wait_paging_at(device,request.PagingFenceValue,3u,slot->Token)));
  UINT values[3]={(UINT)slot->CanonicalGpuVa,(UINT)(slot->CanonicalGpuVa>>32),(UINT)ok};
  if (!ok) device->GpuvaFailure = FAILED(hr) && hr != E_PENDING ? hr : E_FAIL;
  AdmissionUmdDiagnostic("measure-remap",hr,values,ARRAYSIZE(values));
  return ok;
}

/* C53 B0: the slot's tile aliases onto a fresh allocation at their offsets
 * (replace_canonical); 0 if any remap failed. */
static int map_aliases_as(ADMISSION_UMD_DEVICE *device,
                          const ADMISSION_UMD_SCREEN_BUFFER *slot,
                          D3DKMT_HANDLE allocation) {
  ADMISSION_UMD_VA_ALIAS aliases[16];
  UINT count=0, index, moved=0;
  int ok=1;
  for(;;) {
    /* a snapshot in chunks: the table is only changed by this thread */
    AcquireSRWLockShared(&device->ScreenBufferLock);
    count=0;
    for(index=moved;index<device->VaAliasCount && count<ARRAYSIZE(aliases);++index)
      if(device->VaAliases[index].Token==slot->Token) aliases[count++]=device->VaAliases[index];
    const UINT scanned=index;
    ReleaseSRWLockShared(&device->ScreenBufferLock);
    for(index=0;index<count;++index) {
      D3DDDI_MAPGPUVIRTUALADDRESS request={};
      request.hPagingQueue=device->PagingQueue;
      request.BaseAddress=aliases[index].Va;
      request.hAllocation=allocation;
      request.OffsetInPages=aliases[index].OffsetPages;
      request.SizeInPages=aliases[index].Pages;
      request.Protection.Write=(aliases[index].Protection & AGX_GPUVA_MAP_WRITE)!=0;
      request.Protection.Execute=(aliases[index].Protection & AGX_GPUVA_MAP_EXECUTE)!=0;
      unsigned wait_pfnMapGpuVirtualAddressCb=AdmissionUmdWaitBegin(AgxWaitMapGpuVa);
      HRESULT hr=device->KernelCallbacks->pfnMapGpuVirtualAddressCb(
          device->RuntimeDevice.handle,&request);
      AdmissionUmdWaitEnd(wait_pfnMapGpuVirtualAddressCb);
      va_record(device,7u,slot->Token,allocation,request.BaseAddress,request.SizeInPages<<12,hr);
      ok&=(SUCCEEDED(hr) || hr==E_PENDING) && request.VirtualAddress==aliases[index].Va &&
          (hr!=E_PENDING || (request.PagingFenceValue &&
                             wait_paging_at(device,request.PagingFenceValue,3u,slot->Token)));
    }
    if(scanned>=device->VaAliasCount) break;
    moved=scanned;
  }
  UINT values[2]={(UINT)ok,device->VaAliasCount};
  AdmissionUmdDiagnostic("measure-remap-aliases",ok?S_OK:E_FAIL,values,ARRAYSIZE(values));
  return ok;
}

/* EXP1011: the no-op residency is a property of one VidMm allocation (EXP1009
 * trace; ~1 % of fresh allocations): neither re-requesting residency nor
 * re-mapping repairs it. Give the slot a fresh canonical allocation at the
 * same GPU VA (Mesa keeps its VA), make it resident, map it, and release the
 * affected one. Staging, holds and the slot identity are unchanged. */
static int replace_canonical(ADMISSION_UMD_DEVICE *device,
                             ADMISSION_UMD_SCREEN_BUFFER *slot) {
  D3DKMT_HANDLE fresh=0, old=slot->KernelAllocation;
  if(slot->Direct || slot->SystemDirect || slot->Borrowed || !old || !slot->CanonicalGpuVa ||
     !device->KernelCallbacks->pfnMakeResidentCb) return 0;
  device->GpuvaFailure = S_OK;
  HRESULT hr=AdmissionUmdScreenNewCanonical(device,slot->ClassId,slot->Flags,
                                            slot->Bytes,&fresh);
  int ok=SUCCEEDED(hr) && fresh;
  if(ok) {
    UINT priority=D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    D3DDDI_MAKERESIDENT request={};
    hr=residency_request(device,&request,&fresh,1u,&priority);
    va_record(device,6u,slot->Token,fresh,0,request.PagingFenceValue,hr);
    ok=(SUCCEEDED(hr) || hr==E_PENDING) &&
        (hr!=E_PENDING || (request.PagingFenceValue &&
                           wait_paging_at(device,request.PagingFenceValue,4u,slot->Token)));
  }
  if(ok) ok=map_canonical_as(device,slot,fresh);
  int aliases_moved=1;
  if(ok) aliases_moved=map_aliases_as(device,slot,fresh);
  if(ok) {
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    slot->KernelAllocation=fresh;slot->Resident=TRUE;
    slot->TrimRecency=device->NextRenderFence+1u;
    AdmissionUmdStagingInvalidate(&slot->Sync);
    AdmissionUmdStagingChunksInvalidate(&slot->Chunks);
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    /* C53 B0: an alias still on the old allocation keeps it alive */
    HRESULT freed=aliases_moved ? AdmissionUmdScreenFreeAllocation(device,old) : S_FALSE;
    AdmissionUmdVaRecordDeallocate(device,slot->Token,old,slot->CanonicalGpuVa,freed);
  } else if(fresh) {
    (void)AdmissionUmdScreenFreeAllocation(device,fresh);
  }
  UINT values[3]={(UINT)old,(UINT)fresh,(UINT)ok};
  if (!ok && !FAILED(device->GpuvaFailure))
    device->GpuvaFailure = FAILED(hr) && hr != E_PENDING ? hr : E_FAIL;
  AdmissionUmdDiagnostic("measure-replace-canonical",hr,values,ARRAYSIZE(values));
  return ok;
}

static int query_canonical(ADMISSION_UMD_DEVICE *device,
                           ADMISSION_UMD_SCREEN_BUFFER *slot,
                           APPLE_AGX_G3_COPY_REQUEST *payload) {
  int ok=copy_escape(device,payload) && payload->ProcessGeneration &&
      payload->MappingGeneration;
  const HRESULT cause = device->GpuvaFailure;
  /* A busy kernel says nothing against the allocation: keep its content. */
  if (!ok && (device->CopyBusy || device->DrawTerminal || cause == D3DDDIERR_DEVICEREMOVED ||
      cause == DXGI_ERROR_DEVICE_REMOVED || cause == DXGI_ERROR_DEVICE_HUNG ||
      cause == DXGI_ERROR_DEVICE_RESET || cause == DXGI_ERROR_DRIVER_INTERNAL_ERROR))
    return 0;
  if(!ok && replace_canonical(device,slot)) {
    payload->Allocation=slot->KernelAllocation;
    payload->Operation=APPLE_AGX_G3_COPY_QUERY;payload->Offset=0;
    payload->TransferBytes=0;payload->ProcessGeneration=0;payload->MappingGeneration=0;
    ok=copy_escape(device,payload) && payload->ProcessGeneration &&
        payload->MappingGeneration;
  }
  if(ok) slot->Queried=TRUE;
  return ok;
}

/* T13: GetWriteWatch does not specify address ordering. Compare integer
 * addresses, not pointers to unrelated C objects. */
static int heap_staging_page_compare(const void *a, const void *b) {
  const ULONG_PTR x = (ULONG_PTR)*(PVOID const *)a;
  const ULONG_PTR y = (ULONG_PTR)*(PVOID const *)b;
  return x < y ? -1 : x != y;
}

/* Query/residency/generation and the submission holds are owned by the caller.
 * GetWriteWatch RESET snapshots writes atomically BEFORE copying. Stores to
 * other data during the copy stay watched for the next submission. A failed
 * partial upload invalidates Sync so a retry restores the entire allocation.
 * No hash or scan of clean UPLOAD heaps is needed. */
static int heap_staging_transfer(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_SCREEN_BUFFER *slot, APPLE_AGX_G3_COPY_REQUEST *payload,
    bool download, UINT *transfer_count, ULONGLONG *transfer_bytes) {
  BYTE *cpu = slot->PrivateStaging;
  const SIZE_T bytes = (SIZE_T)slot->Bytes;
  const bool full = !slot->Sync.Valid || !slot->WriteWatch;
  bool fresh_shadow = false;
  AdmissionUmdStagingInvalidate(&slot->Sync);
  if (!cpu || !bytes || bytes != slot->Bytes) return 0;
  /* Only GPU-written BOs with an exposed CPU map need a merge baseline.
   * An unmapped private slot has no CPU writer (cpu_quiet); PrepareCpuMap
   * downloads its pending GPU output before publishing the first pointer.
   * Capture mapped baselines before the watch snapshot and submission,
   * never after GPU writes. Keep existing baselines across later unmaps. */
  if (slot->GpuWritten && slot->Mapped && !slot->HeapStagingShadow) {
    slot->HeapStagingShadow = (BYTE *)VirtualAlloc(NULL, bytes,
        MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!slot->HeapStagingShadow) return 0;
    CopyMemory(slot->HeapStagingShadow, cpu, bytes);
    fresh_shadow = true;
  }
  PVOID *pages = NULL;
  ULONG_PTR page_count = 0;
  DWORD granularity = 0;
  if (!download && slot->WriteWatch) {
    SYSTEM_INFO info = {};
    GetSystemInfo(&info);
    if (!info.dwPageSize) return 0;
    const SIZE_T capacity = (bytes - 1) / info.dwPageSize + 1;
    if (capacity > (SIZE_T)-1 / sizeof(PVOID)) return 0;
    pages = (PVOID *)HeapAlloc(GetProcessHeap(), 0, capacity * sizeof(PVOID));
    if (!pages) return 0;
    page_count = capacity;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, cpu, bytes, pages, &page_count, &granularity) ||
        !granularity || granularity > APPLE_AGX_G3_COPY_CAPACITY || page_count > capacity) {
      HeapFree(GetProcessHeap(), 0, pages);
      return 0;
    }
    qsort(pages, (SIZE_T)page_count, sizeof(PVOID), heap_staging_page_compare);
    for (ULONG_PTR i = 0; i < page_count; ++i) {
      const ULONG_PTR at = (ULONG_PTR)pages[i] - (ULONG_PTR)cpu;
      if ((ULONG_PTR)pages[i] < (ULONG_PTR)cpu || at >= bytes || at % granularity ||
          (i && pages[i] == pages[i - 1])) {
        HeapFree(GetProcessHeap(), 0, pages);
        return 0;
      }
      device->HeapStagingDirtyBytes += bytes - at < granularity ? bytes - at : granularity;
    }
  }
  bool ok = true;
  SIZE_T cursor = 0;
  ULONG_PTR page = 0;
  while (download ? cursor < bytes : (full ? cursor < bytes : page < page_count)) {
    SIZE_T offset, count;
    if (download || full) {
      offset = cursor;
      count = bytes - cursor < APPLE_AGX_G3_COPY_CAPACITY ? bytes - cursor : APPLE_AGX_G3_COPY_CAPACITY;
      cursor += count;
    } else {
      offset = (ULONG_PTR)pages[page++] - (ULONG_PTR)cpu;
      count = bytes - offset < granularity ? bytes - offset : granularity;
      /* Driver copy-out also dirties write-watch pages. Compare only those
       * pages against the canonical baseline, never scan the clean heap. */
      if (slot->HeapStagingShadow && !fresh_shadow &&
          !memcmp(cpu + offset, slot->HeapStagingShadow + offset, count)) continue;
      while (page < page_count && (ULONG_PTR)pages[page] - (ULONG_PTR)cpu == offset + count &&
             count + granularity <= APPLE_AGX_G3_COPY_CAPACITY) {
        SIZE_T next = bytes - offset - count < granularity ? bytes - offset - count : granularity;
        if (slot->HeapStagingShadow && !fresh_shadow &&
            !memcmp(cpu + offset + count, slot->HeapStagingShadow + offset + count, next)) break;
        count += next;
        ++page;
      }
    }
    payload->Operation = download ? APPLE_AGX_G3_COPY_DOWNLOAD : APPLE_AGX_G3_COPY_UPLOAD;
    payload->Offset = offset;
    payload->TransferBytes = (UINT)count;
    if (!download) CopyMemory(payload->Data, cpu + offset, count);
    if (!copy_escape(device, payload)) { ok = false; break; }
    if (download) {
      if (slot->HeapStagingShadow) {
        /* Byte stores preserve concurrent CPU changes to disjoint bytes,
         * even inside a dirty page. A CPU/GPU race on the same byte is the
         * application's synchronization violation, as with native mapping. */
        volatile BYTE *mapped = cpu + offset;
        const BYTE *before = slot->HeapStagingShadow + offset;
        for (SIZE_T i = 0; i < count; ++i)
          if (before[i] != payload->Data[i] && mapped[i] == before[i]) mapped[i] = payload->Data[i];
      } else CopyMemory(cpu + offset, payload->Data, count);
      device->HeapStagingDownloadBytes += count;
    } else device->HeapStagingUploadBytes += count;
    /* Baseline is what was actually transferred, not a later CPU snapshot. */
    if (slot->HeapStagingShadow) CopyMemory(slot->HeapStagingShadow + offset, payload->Data, count);
    if (transfer_count) ++*transfer_count;
    if (transfer_bytes) *transfer_bytes += count;
  }
  if (pages) HeapFree(GetProcessHeap(), 0, pages);
  if (ok) slot->Sync.Valid = TRUE;
  /* Never reset after the copies: that would erase concurrent CPU stores. */
  return ok ? 1 : 0;
}

/* RC68: APPLE_AGX_G3_COPY_FLAG_UNREFERENCED when no submission of this
 * device that may still run holds the slot (AppleAgxG3CopySlotUnreferenced).
 * Call after the LastUseFence wait of an upload; the KMD then lets this
 * slot's copies run beside the device's own job instead of draining it. */
static UINT copy_unreferenced(ADMISSION_UMD_DEVICE *device,
                              const ADMISSION_UMD_SCREEN_BUFFER *slot) {
  /* Control run: the exact value 0, set before the app starts, restores the
   * R157 drain (no proof is sent). Read once per process. */
  static volatile LONG proof_mode = -1;
  if (proof_mode < 0) {
    char value[2] = {};
    (void)InterlockedExchange(&proof_mode,
        GetEnvironmentVariableA("APPLE_AGX_COPY_ESCAPE_PROOF", value, sizeof(value)) == 1u &&
        value[0] == '0' ? 0 : 1);
  }
  if (!proof_mode) return 0u;
  const uint64_t completed = (uint64_t)InterlockedCompareExchange64(
      &device->RenderCompletedFence, 0, 0);
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const int unreferenced = AppleAgxG3CopySlotUnreferenced(slot->SubmissionHolds,
      slot->CopyHeld, slot->SourceHolds, slot->Borrowed, slot->Direct,
      device->DrawTerminal, slot->LastUseFence, completed);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return unreferenced ? APPLE_AGX_G3_COPY_FLAG_UNREFERENCED : 0u;
}

static int transfer_heap_slot(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_SCREEN_BUFFER *slot, bool download,
    UINT *transfer_count, ULONGLONG *transfer_bytes) {
  /* Clean persistent UPLOAD maps pay one constant-size query, no heap-sized
   * address array, copy escape, residency wait or CPU content scan. */
  if (!download && slot->Sync.Valid && slot->WriteWatch &&
      (!slot->GpuWritten || slot->HeapStagingShadow)) {
    PVOID page = NULL;
    ULONG_PTR count = 1;
    DWORD granularity = 0;
    if (!GetWriteWatch(0, slot->PrivateStaging, (SIZE_T)slot->Bytes,
                       &page, &count, &granularity) && !count) return 1;
  }
  if (!download && slot->SubmissionHolds > 1u && slot->LastUseFence &&
      !wait_object(device, device->RenderSyncObject, slot->LastUseFence)) return 0;
  auto *payload = (APPLE_AGX_G3_COPY_REQUEST *)HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(APPLE_AGX_G3_COPY_REQUEST));
  if (!payload) return 0;
  payload->Magic = APPLE_AGX_G3_COPY_MAGIC;
  payload->Version = APPLE_AGX_G3_COPY_VERSION;
  payload->Bytes = sizeof(*payload);
  payload->Allocation = slot->KernelAllocation;
  payload->GpuVa = slot->CanonicalGpuVa;
  payload->Operation = APPLE_AGX_G3_COPY_QUERY;
  payload->Reserved = copy_unreferenced(device, slot);
  /* A download cannot reconstruct GPU output by replacing its allocation. */
  int ok = download ? (copy_escape(device, payload) && payload->ProcessGeneration && payload->MappingGeneration)
                    : query_canonical(device, slot, payload);
  if (ok) ok = heap_staging_transfer(device, slot, payload, download, transfer_count, transfer_bytes);
  if (!ok) AdmissionUmdStagingInvalidate(&slot->Sync);
  HeapFree(GetProcessHeap(), 0, payload);
  return ok;
}

/* RC65: a persistent CPU-written heap whose dirty pages may go through the
 * upload ring. Sync.Valid: staging equals canonical except for watched
 * pages, so the dirty set is the whole difference (a full restore keeps the
 * escape path). Mapped: unmapped private slots have no CPU writer and are
 * never uploaded per submission (cpu_quiet). No GPU writer: a GpuWritten or
 * shadowed slot needs the copy-out merge of heap_staging_transfer. Native
 * (SystemDirect) and borrowed/direct slots have no private staging. */
static bool upload_ring_eligible(const ADMISSION_UMD_SCREEN_BUFFER *slot) {
  return slot->Active && !slot->Transition && slot->HeapStaging && slot->WriteWatch &&
      slot->PrivateStaging && slot->Mapped && slot->LockedBase == slot->PrivateStaging &&
      slot->Sync.Valid && slot->Queried && !slot->GpuWritten && !slot->HeapStagingShadow &&
      !slot->Borrowed && !slot->Direct && !slot->SystemDirect && !slot->UploadRingPending &&
      slot->KernelAllocation && slot->CanonicalGpuVa && slot->Bytes;
}

/* Sorted, validated offsets of the watched pages, then the copy plan. */
static unsigned int upload_ring_plan(PVOID *pages, ULONG_PTR count, const BYTE *cpu,
    SIZE_T bytes, DWORD granularity, unsigned long long *offsets, unsigned int target,
    ADMISSION_UMD_UPLOAD_COPY *runs, unsigned int capacity, unsigned long long *slice) {
  *slice = 0ULL;
  if (count > ADMISSION_UMD_UPLOAD_RING_PAGES) return ~0u;
  qsort(pages, (SIZE_T)count, sizeof(PVOID), heap_staging_page_compare);
  for (ULONG_PTR i = 0; i < count; ++i) {
    if ((ULONG_PTR)pages[i] < (ULONG_PTR)cpu) return ~0u;
    offsets[i] = (unsigned long long)((ULONG_PTR)pages[i] - (ULONG_PTR)cpu);
  }
  return AdmissionUmdUploadPlan(offsets, (unsigned int)count, (unsigned int)granularity,
      (unsigned long long)bytes, ADMISSION_UMD_UPLOAD_RING_GAP, target, runs, capacity, slice);
}

static void upload_ring_invalidate(ADMISSION_UMD_DEVICE *device, uint64_t token) {
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  auto *slot = find_slot(device, token);
  if (slot) AdmissionUmdStagingInvalidate(&slot->Sync);
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
}

/* Caller holds the owner lock (no concurrent submission, map or release of
 * this slot). The canonical BO is never written here: only the recorded GPU
 * copy writes it, after every earlier reader in GPU order. The write watch
 * is previewed without reset first, so a refused reservation consumes
 * nothing; the reset snapshot is taken immediately before the CPU copy, and
 * stores after it stay watched for the next Execute or submission. */
static int upload_ring_stage_slot(ADMISSION_UMD_DEVICE *device, uint64_t token,
    unsigned int target, ADMISSION_UMD_UPLOAD_RING *ring,
    ADMISSION_UMD_UPLOAD_COPY *copies, unsigned int capacity, unsigned int *count) {
  if (!device || !ring || ring->Disabled || !ring->Cpu || !copies || !count ||
      *count > capacity) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const ADMISSION_UMD_SCREEN_BUFFER *slot = find_slot(device, token);
  const bool eligible = slot && upload_ring_eligible(slot);
  BYTE *cpu = eligible ? slot->PrivateStaging : NULL;
  const SIZE_T bytes = eligible ? (SIZE_T)slot->Bytes : 0u;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if (!cpu || !bytes) return 0;
  if (!ring->Scratch) {
    ring->Scratch = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)ADMISSION_UMD_UPLOAD_RING_PAGES *
                              (sizeof(unsigned long long) + sizeof(PVOID)));
    if (!ring->Scratch) return 0;
  }
  auto *offsets = (unsigned long long *)ring->Scratch;
  auto *pages = (PVOID *)(offsets + ADMISSION_UMD_UPLOAD_RING_PAGES);
  ULONG_PTR found = ADMISSION_UMD_UPLOAD_RING_PAGES;
  DWORD granularity = 0;
  if (GetWriteWatch(0, cpu, bytes, pages, &found, &granularity) || !found ||
      !granularity || found > ADMISSION_UMD_UPLOAD_RING_PAGES) return 0;
  ADMISSION_UMD_UPLOAD_COPY *runs = copies + *count;
  unsigned long long need = 0ULL;
  unsigned int planned = found == ADMISSION_UMD_UPLOAD_RING_PAGES ? ~0u :
      upload_ring_plan(pages, found, cpu, bytes, granularity, offsets, target, runs,
                       capacity - *count, &need);
  ADMISSION_UMD_RING_SLICE slice = {};
  unsigned int reason = found == ADMISSION_UMD_UPLOAD_RING_PAGES ? ADMISSION_UMD_UPLOAD_FALLBACK_LARGE :
      planned == ~0u || !planned ? ADMISSION_UMD_UPLOAD_FALLBACK_COPIES : 0u;
  if (!reason && (need > ring->Ring.Capacity ||
      !AdmissionUmdRingReserve(&ring->Ring, (unsigned int)need, ADMISSION_UMD_UPLOAD_RING_ALIGN,
                               0u, &slice))) reason = ADMISSION_UMD_UPLOAD_FALLBACK_SPACE;
  if (reason) {
    ++ring->Fallbacks;
    ring->FallbackBytes += (unsigned long long)found * granularity;
    ring->FallbackReasons |= reason;
    return 0;
  }
  found = ADMISSION_UMD_UPLOAD_RING_PAGES;
  if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, cpu, bytes, pages, &found, &granularity) ||
      !granularity || !found || found >= ADMISSION_UMD_UPLOAD_RING_PAGES ||
      (planned = upload_ring_plan(pages, found, cpu, bytes, granularity, offsets, target, runs,
                                  capacity - *count, &need)) == ~0u ||
      !planned || need > slice.Bytes) {
    /* The reset may have consumed pages this slice cannot carry. */
    (void)AdmissionUmdRingCancel(&ring->Ring, slice.Ticket);
    upload_ring_invalidate(device, token);
    ++ring->Invalidated;
    return -1;
  }
  unsigned long long moved = 0ULL;
  for (unsigned int i = 0; i < planned; ++i) {
    CopyMemory(ring->Cpu + slice.Offset + runs[i].RingOffset, cpu + runs[i].Offset, runs[i].Bytes);
    runs[i].RingOffset += slice.Offset;
    moved += runs[i].Bytes;
  }
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  auto *owned = find_slot(device, token);
  auto *pending = &device->ScreenBuffers.RingPending;
  const bool kept = owned && owned->PrivateStaging == cpu && upload_ring_eligible(owned) &&
      AdmissionUmdSlotListReserve(pending, pending->Count + 1u);
  if (kept) {
    owned->UploadRingPending = TRUE;
    pending->Items[pending->Count++] = AdmissionUmdSlotIndexOf(&device->ScreenBuffers, owned);
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if (!kept) {
    (void)AdmissionUmdRingCancel(&ring->Ring, slice.Ticket);
    upload_ring_invalidate(device, token);
    ++ring->Invalidated;
    return -1;
  }
  *count += planned;
  ++ring->Slots;
  ring->Copies += planned;
  ring->Bytes += moved;
  return 1;
}

/* After the copy submission. Accepted: its fence owns every pending slice.
 * Otherwise the copies may never run although their dirty bits are gone:
 * restore those slots in full and keep the slices out of reuse for good. */
static unsigned int upload_ring_finish(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_UPLOAD_RING *ring, int accepted, unsigned long long fence) {
  unsigned int cleared = 0u;
  if (!device || !ring) return 0u;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  auto *pending = &device->ScreenBuffers.RingPending;
  for (UINT i = 0; i < pending->Count; ++i) {
    auto *slot = &device->ScreenBuffers[pending->Items[i]];
    if (!slot->UploadRingPending) continue;
    slot->UploadRingPending = FALSE;
    if (!accepted) AdmissionUmdStagingInvalidate(&slot->Sync);
    ++cleared;
  }
  pending->Count = 0u;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if (ring->Ring.Pending &&
      (!accepted || !AdmissionUmdRingCommitAll(&ring->Ring, fence))) {
    AdmissionUmdRingPoison(&ring->Ring);
    ring->Disabled = 1u;
  }
  return cleared;
}

/* The monitored render fence is the completion proof of the ring copies. */
static void upload_ring_retire(ADMISSION_UMD_DEVICE *device, ADMISSION_UMD_UPLOAD_RING *ring) {
  if (!device || !ring || !ring->Ring.Capacity || ring->Ring.Poisoned ||
      !device->RenderFenceAddress) return;
  const unsigned long long completed = *device->RenderFenceAddress;
  if (completed > ring->Ring.Completed) (void)AdmissionUmdRingRetire(&ring->Ring, completed);
}

int AdmissionUmdGpuvaUploadRingStage(ADMISSION_UMD_DEVICE *device, uint64_t token,
    unsigned int target, ADMISSION_UMD_UPLOAD_RING *ring,
    ADMISSION_UMD_UPLOAD_COPY *copies, unsigned int capacity, unsigned int *count) {
  return upload_ring_stage_slot(device, token, target, ring, copies, capacity, count);
}
unsigned int AdmissionUmdGpuvaUploadRingFinish(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_UPLOAD_RING *ring, int accepted, unsigned long long fence) {
  return upload_ring_finish(device, ring, accepted, fence);
}
void AdmissionUmdGpuvaUploadRingRetire(ADMISSION_UMD_DEVICE *device,
    ADMISSION_UMD_UPLOAD_RING *ring) {
  upload_ring_retire(device, ring);
}
int AdmissionUmdGpuvaNativeStagingSlot(ADMISSION_UMD_DEVICE *device, uint64_t token,
                                       const void *cpu) {
  if (!device || !cpu) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const ADMISSION_UMD_SCREEN_BUFFER *slot = find_slot(device, token);
  const int native = slot && slot->Active && slot->SystemDirect && !slot->PrivateStaging &&
      slot->NativeStagingAddress && slot->NativeStagingAddress == (const BYTE *)cpu;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return native;
}
/* LVL-GPU: whether the slot is the RC25 canonical CPU map (umd_win32_screen.c MapBuffer: residency restored, every page proven
 * in the pool, the lock held while the pointer lives). Only such a source may be read by a GPU copy recorded at replay; each
 * submission then re-proves native residency of the BOs it references. Anything else (unmapped, private staging, borrowed,
 * native staging, no canonical VA) keeps the CPU path. */
int AdmissionUmdGpuvaCanonicalMapped(ADMISSION_UMD_DEVICE *device, uint64_t token) {
  if (!device || !token) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const ADMISSION_UMD_SCREEN_BUFFER *slot = find_slot(device, token);
  const int canonical = device->DirectCpuPool && slot && slot->Active && slot->Mapped && slot->SystemDirect &&
      !slot->PrivateStaging && !slot->Borrowed && !slot->NativeStagingAddress && slot->CanonicalGpuVa &&
      !device->DrawTerminal && !device->ScreenClosing;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return canonical;
}

/* RC64: attributes every copy escape of one slot transfer to its size. */
struct copy_escape_scope {
  ADMISSION_UMD_DEVICE *Device;
  UINT Outer;
  copy_escape_scope(ADMISSION_UMD_DEVICE *device, ULONGLONG bytes)
      : Device(device), Outer(device->CopyEscapeClass) {
    device->CopyEscapeClass = 1u + copy_escape_size_class(bytes);
  }
  ~copy_escape_scope() { Device->CopyEscapeClass = Outer; }
  copy_escape_scope(const copy_escape_scope &) = delete;
  copy_escape_scope &operator=(const copy_escape_scope &) = delete;
};

static int transfer_slot(ADMISSION_UMD_DEVICE *device,
                          ADMISSION_UMD_SCREEN_BUFFER *slot,bool download,
                          UINT *transfer_count,ULONGLONG *transfer_bytes) {
  const copy_escape_scope escape_class(device, slot->Bytes);
  if (slot->HeapStaging)
    return transfer_heap_slot(device, slot, download, transfer_count, transfer_bytes);
  int unchanged=0;
  if(!download) {
    unchanged=staging_unchanged(device,slot);
    if(unchanged<0) return 0;
  }
  {
    UINT values[6]={(UINT)slot->Token,(UINT)(slot->Token>>32),(UINT)download,
        (UINT)unchanged,(UINT)slot->Bytes,
        (UINT)slot->Mapped|((UINT)slot->Borrowed<<1)|((UINT)slot->GpuWritten<<2)|
        ((UINT)slot->Queried<<3)|((UINT)(slot->PrivateStaging!=NULL)<<4)};
    AdmissionUmdDiagnostic("ddi-slot-xfer",S_OK,values,ARRAYSIZE(values));
  }
  if(unchanged) return 1;
  /* EXP1093: the other in-flight submission may still read this slot's
   * canonical copy; it completes before the copy overwrites it. */
  if(!download && slot->SubmissionHolds>1u && slot->LastUseFence &&
     !wait_object(device,device->RenderSyncObject,slot->LastUseFence)) return 0;
  AdmissionUmdStagingInvalidate(&slot->Sync);
  auto *payload=(APPLE_AGX_G3_COPY_REQUEST *)HeapAlloc(
      GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(APPLE_AGX_G3_COPY_REQUEST));
  if(!payload) return 0;
  payload->Magic=APPLE_AGX_G3_COPY_MAGIC;payload->Version=APPLE_AGX_G3_COPY_VERSION;
  payload->Bytes=sizeof(*payload);payload->Allocation=slot->KernelAllocation;
  payload->GpuVa=slot->CanonicalGpuVa;payload->Operation=APPLE_AGX_G3_COPY_QUERY;
  payload->Reserved=copy_unreferenced(device,slot);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  (void)AdmissionUmdGpuvaFrameArm(device, slot->KernelAllocation,
                                   slot->CanonicalGpuVa);
#endif
  UINT step=1u; /* EXP870 diagnostic: 1 query 2 lock 3 transfer 4 unmap 5 unlock */
  HRESULT lock_hr=S_OK;
  int success=query_canonical(device,slot,payload);
  if(success) step=2u;
  BYTE *address=(BYTE *)slot->LockedBase;
  if(!slot->Mapped && slot->PrivateStaging) address=slot->PrivateStaging;
  bool temporary=!slot->Mapped && !slot->PrivateStaging, locked=false;
  bool two=slot->Mapped && slot->Lock2Held;
  if(success && temporary) {
    D3DDDICB_LOCK lock={};lock.hAllocation=slot->StagingAllocation;
    lock.Flags.LockEntire=1;
    unsigned wait_pfnLockCb_2=AdmissionUmdWaitBegin(AgxWaitLockTransfer);
    lock_hr=staging_lock(device,slot,AgxWaitLockTransfer,&lock,&two);
    AdmissionUmdWaitEnd(wait_pfnLockCb_2);
    locked=SUCCEEDED(lock_hr);
    if (locked) AdmissionUmdScreenCpuAccessEvent(device, slot->Token, AdmissionCpuLock);
    if(locked) address=(BYTE *)lock.pData;
    success=locked && address && lock.hAllocation==slot->StagingAllocation;
    if(locked && lock.hAllocation!=slot->StagingAllocation) {
      /* No Discard was requested: renaming violates the callback contract. */
      device->DrawTerminal=TRUE;success=0;
    }
  }
  if(success && (!address || !payload->ProcessGeneration || !payload->MappingGeneration)) success=0;
  if(success) step=3u;
  /* EXP999: skip chunks whose content equals the canonical copy. */
  bool chunked=AdmissionUmdStagingChunked(slot->Bytes,APPLE_AGX_G3_COPY_CAPACITY)!=0;
  ULONGLONG moved=0u;
  if(success) for(uint64_t offset=0;offset<slot->Bytes;) {
    UINT count=(UINT)((slot->Bytes-offset)>APPLE_AGX_G3_COPY_CAPACITY ?
        APPLE_AGX_G3_COPY_CAPACITY : slot->Bytes-offset);
    UINT chunk=(UINT)(offset/APPLE_AGX_G3_COPY_CAPACITY);
    unsigned long long chunk_hash=0;
    if(!download && chunked) {
      chunk_hash=AdmissionUmdStagingHash(address+offset,count);
      if(AdmissionUmdStagingChunkCurrent(&slot->Chunks,chunk,chunk_hash)) {
        offset+=count;continue;
      }
    }
    payload->Operation=download ? APPLE_AGX_G3_COPY_DOWNLOAD : APPLE_AGX_G3_COPY_UPLOAD;
    payload->Offset=offset;payload->TransferBytes=count;
    if(!download) CopyMemory(payload->Data,address+offset,count);
    if(!copy_escape(device,payload)) {success=0;break;}
    if(download) CopyMemory(address+offset,payload->Data,count);
    if(chunked)
      AdmissionUmdStagingChunkStore(&slot->Chunks,chunk,download ?
          AdmissionUmdStagingHash(address+offset,count) : chunk_hash);
    if(transfer_count) ++*transfer_count;
    if(transfer_bytes) *transfer_bytes+=count;
    moved+=count;
    offset+=count;
  }
  if(success && chunked) AdmissionUmdStagingChunksValidate(&slot->Chunks);
  /* A busy kernel copied nothing of the refused chunk: the hashes still name
   * the canonical content, so the later upload of a presentation surface sends
   * only the chunks that the CPU changed. */
  else if(download || !slot->Direct || !device->CopyBusy)
    AdmissionUmdStagingChunksInvalidate(&slot->Chunks);
  /* Staging now equals the canonical allocation in both directions. */
  if(success) {
    AdmissionUmdStagingRecord(&slot->Sync,
        AdmissionUmdStagingHash(address,slot->Bytes),slot->Bytes);
    staging_clean(slot,address);
  }
  /* EXP989 receipt-only: sampled content of what crossed CPU<->GPU. */
  if(success) {
    UINT samples=0u,nonzero=0u;
    for(uint64_t at=0;at+4u<=slot->Bytes;at+=256u) {
      UINT word; CopyMemory(&word,address+at,sizeof(word));
      ++samples; if(word) ++nonzero;
    }
    /* the last value: bytes that crossed (current chunks are skipped) */
    UINT values[9]={(UINT)download,(UINT)slot->Token,(UINT)slot->Bytes,nonzero,samples,
        slot->ClassId,(UINT)temporary | ((UINT)slot->Mapped<<1) |
        ((UINT)slot->Borrowed<<2) | ((UINT)slot->Direct<<3),(UINT)slot->KernelAllocation,
        (UINT)moved};
    AdmissionUmdDiagnostic("measure-xfer",S_OK,values,ARRAYSIZE(values));
  }
  /* Borrowed/imported storage must be unlocked before publication. Native
   * persistent maps can be uncached only through the native BO owner. */
  if(success) step=4u;
  bool uncache=slot->Borrowed && slot->Mapped;
  if(uncache && !slot->NativeMapRelease(slot->NativeBo,address,FALSE)) {
    device->DrawTerminal=TRUE;success=0;uncache=false;
  }
  if(locked || (address && uncache)) {
    /* EXP1059: a Direct shadow map is ordinary memory, not a VidMm lock. */
    bool shadow=!locked && slot->PrivateStaging && address==slot->PrivateStaging;
    if(!shadow &&
       FAILED(AdmissionUmdScreenUnlock(device,slot->StagingAllocation,two))) {
      /* Keep the lock and both allocation owners; teardown is uncertain. */
      if(temporary) {
        AcquireSRWLockExclusive(&device->ScreenBufferLock);
        slot->LockedBase=address;slot->Mapped=TRUE;slot->Lock2Held=two;
        ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      }
      device->DrawTerminal=TRUE;success=0;
    } else {
      if (!shadow) AdmissionUmdScreenCpuAccessEvent(device, slot->Token, AdmissionCpuUnlock);
      if(uncache) {
        if(!slot->NativeMapRelease(slot->NativeBo,address,TRUE)) {
          device->DrawTerminal=TRUE;success=0;
        }
        AcquireSRWLockExclusive(&device->ScreenBufferLock);
        slot->LockedBase=NULL;slot->Mapped=FALSE;slot->LockedAccess=0;slot->Lock2Held=FALSE;
        ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      }
    }
  }
  /* A poll that found the kernel busy is no failure: it left no trace here
   * and must stay cheap. */
  if(!success && !(device->CopyBusy && device->CopyNoWait)) {
    /* The last value is what the kernel answered the last escape. */
    UINT values[10]={step,(UINT)download,(UINT)(slot->CanonicalGpuVa>>32),
        (UINT)slot->CanonicalGpuVa,(UINT)slot->Bytes,(UINT)lock_hr,
        (UINT)temporary | ((UINT)locked<<1) | ((UINT)(address!=NULL)<<2) |
        ((UINT)slot->Mapped<<3) | ((UINT)slot->Borrowed<<4),
        (UINT)payload->ProcessGeneration,(UINT)payload->MappingGeneration,
        (UINT)device->GpuvaFailure};
    AdmissionUmdDiagnostic("reject-copy-slot",E_FAIL,values,ARRAYSIZE(values));
    va_dump(device,slot->Token,slot->CanonicalGpuVa,slot->KernelAllocation);
  }
  HeapFree(GetProcessHeap(),0,payload);return success;
}

/* Reads a slot's GPU result into its CPU copy. A failure is the caller's: no
 * CPU may read or write that copy, which is older than the canonical one, so
 * the map or the submission fails. The canonical allocation and GpuWritten
 * keep the result; DownloadMissed keeps every upload off it until a later
 * download succeeds. */
static int download_slot(ADMISSION_UMD_DEVICE *device,
                         ADMISSION_UMD_SCREEN_BUFFER *slot,
                         UINT *transfer_count,ULONGLONG *transfer_bytes) {
  device->CopyBusy=FALSE;
  if(transfer_slot(device,slot,true,transfer_count,transfer_bytes)) {
    slot->DownloadMissed=FALSE;
    return 1;
  }
  slot->DownloadMissed=TRUE;
  if(device->CopyBusy && !device->CopyNoWait) { /* a poll is no miss */
    ++device->CopyBusyMissed;
    copy_busy_receipt(device,3u,device->GpuvaFailure,APPLE_AGX_G3_COPY_DOWNLOAD,
                      slot->CanonicalGpuVa,0u);
  }
  return 0;
}

/* Uploads a slot's CPU copy; never one that a missed download left stale. */
static int upload_slot(ADMISSION_UMD_DEVICE *device,
                       ADMISSION_UMD_SCREEN_BUFFER *slot,
                       UINT *transfer_count,ULONGLONG *transfer_bytes) {
  if(slot->DownloadMissed) return 0;
  device->CopyBusy=FALSE;
  if(!transfer_slot(device,slot,false,transfer_count,transfer_bytes)) return 0;
  if(slot->UploadMissed) {
    slot->UploadMissed=FALSE;
    --device->UploadsPending;
    copy_busy_receipt(device,5u,S_OK,APPLE_AGX_G3_COPY_UPLOAD,slot->CanonicalGpuVa,0u);
  }
  return 1;
}

/* The CPU writes of a presentation surface, at unmap or before its present: a
 * busy kernel delays the picture and does not fail the device. The shadow then
 * holds the newest content (UploadMissed): the next map, the next present or
 * the next submission that uses the surface sends it first, and any flush or
 * submission of the device sends it when nobody uses the surface.
 * Limit: the surface may be shared and no write sequence of the other devices
 * reaches user mode. What another device wrote between the missed upload and
 * the late one is overwritten where the CPU changed the same 64-KiB chunk; the
 * other chunks are not sent. A surface too large for chunk hashes is sent
 * whole. */
static int upload_presentation_slot(ADMISSION_UMD_DEVICE *device,
                                    ADMISSION_UMD_SCREEN_BUFFER *slot) {
  device->CopyMayMiss=TRUE;
  const int sent=upload_slot(device,slot,NULL,NULL);
  device->CopyMayMiss=FALSE;
  if(sent) return 1;
  if(!device->CopyBusy || device->DrawTerminal) return 0;
  device->CopyBusy=FALSE;
  device->GpuvaFailure=S_OK;
  if(slot->UploadMissed) return 1;
  slot->UploadMissed=TRUE;
  ++device->UploadsPending;
  ++device->CopyBusyDelayed;
  copy_busy_receipt(device,4u,S_OK,APPLE_AGX_G3_COPY_UPLOAD,slot->CanonicalGpuVa,0u);
  return 1;
}

/* One question per surface, no wait. A lasting refusal ends the attempts: the
 * picture is lost, the device is not. Costs one read while none is pending. */
void AdmissionUmdGpuvaRetryUploads(ADMISSION_UMD_DEVICE *device) {
  if(!device || !device->UploadsPending || device->DrawTerminal) return;
  const HRESULT failure=device->GpuvaFailure;
  const BOOL nowait=device->CopyNoWait;
  device->CopyNoWait=TRUE;
  for(UINT i=0;i<ADMISSION_UMD_SCREEN_BUFFER_SCAN(device) &&
                device->UploadsPending && !device->DrawTerminal;++i) {
    auto *slot=&device->ScreenBuffers[i];
    if(!slot->UploadMissed || slot->Mapped || slot->Transition ||
       slot->SubmissionHolds || slot->SourceHolds || slot->CopyHeld) continue;
    device->CopyBusySpent=0ULL;
    if(!upload_presentation_slot(device,slot)) {
      slot->UploadMissed=FALSE;
      --device->UploadsPending;++device->CopyBusyLost;
    }
  }
  device->CopyNoWait=nowait;
  device->GpuvaFailure=failure;
}

/* The content is gone after this: one attempt that may wait once. */
void AdmissionUmdGpuvaLastUpload(ADMISSION_UMD_DEVICE *device,
                                 ADMISSION_UMD_SCREEN_BUFFER *slot) {
  if(!slot->UploadMissed) return;
  const HRESULT failure=device->GpuvaFailure;
  device->CopyBusySpent=ADMISSION_UMD_COPY_BUSY_BUDGET_MS-1u;
  (void)upload_presentation_slot(device,slot);
  device->GpuvaFailure=failure;
}

void AdmissionUmdGpuvaCopyBusyTotals(ADMISSION_UMD_DEVICE *device) {
  if(!device || !(device->CopyBusyRetries | device->CopyBusyMissed |
                  device->CopyBusyDelayed | device->CopyBusyLost)) return;
  UINT values[4]={device->CopyBusyRetries,device->CopyBusyMissed,
      device->CopyBusyDelayed,device->CopyBusyLost};
  AdmissionUmdDiagnostic("measure-copy-busy-total",S_OK,values,ARRAYSIZE(values));
}

/* EXP1059: a Direct slot (an imported presentation surface) has no
 * CPU-visible allocation, so a CPU map used to fail and callers such as
 * UpdateSubresourceUP wrote through a null view (ApplicationFrameHost
 * c0000005).  Serve the map from a private shadow: download the canonical
 * content on map; upload the changed chunks through the copy escape before a
 * submission or a present uses the surface (dropping the map, as for borrowed
 * staging) or at unmap.  Mesa has already synchronized the GPU users. */
static bool direct_shadow_slot(const ADMISSION_UMD_SCREEN_BUFFER *slot) {
  return slot && slot->Direct && !slot->SystemDirect &&
         !slot->StagingAllocation && slot->KernelAllocation &&
         slot->CanonicalGpuVa && slot->Bytes;
}

/* EXP995: staging of a slot that is neither CPU-mapped nor borrowed (shared
 * with another device) is read or written by nobody until a CPU map exists.
 * Such slots skip the post-submission download (GpuWritten stays pending until
 * AdmissionUmdGpuvaPrepareCpuMap) and the per-submission staging inspection. */
static bool cpu_quiet(const ADMISSION_UMD_SCREEN_BUFFER *slot) {
  return !slot->Mapped && !slot->Borrowed;
}

/* The held slots a completed submission downloads (transfer_held(true)):
 * GPU-written, CPU-visible (mapped or shared) and not presentation-direct. */
static bool download_due(const ADMISSION_UMD_SCREEN_BUFFER *slot) {
  return slot->CopyHeld && !slot->Direct && !slot->SystemDirect &&
         (slot->Flags & AppleAgxWin32BufferGpuWrite) && slot->GpuWritten &&
         !cpu_quiet(slot);
}

static int transfer_held(ADMISSION_UMD_DEVICE *device,bool download) {
#ifdef APPLE_AGX_NATIVE_STAGING
  /* Publish persistent WC CPU writes before any native consumer, and order
   * CPU reads after completion on the return path. No per-copy syscall. */
  MemoryBarrier();
  UINT nativeCount = 0u;
  ULONGLONG nativeBytes = 0ULL;
#endif
  UINT measured_count=0u;
  ULONGLONG measured_bytes=0u;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER phase_start;
  (void)QueryPerformanceCounter(&phase_start);
#endif
  if(!device->KernelCallbacks->pfnLockCb || !device->KernelCallbacks->pfnUnlockCb)
    return 0;
  device->CopyBusySpent=0ULL;
  /* EXP1003: one touch before the first copy into any never-queried slot. */
  if(!download) {
    uint64_t fresh=0;
    for(UINT i=0;i<HELD_COUNT(device) && !fresh;++i) {
      auto *slot=HELD_SLOT(device,i);
      if(slot->CopyHeld && !slot->Direct && !slot->SystemDirect && !slot->Queried &&
         !(cpu_quiet(slot) && (slot->Sync.Valid || slot->DownloadMissed))) fresh=slot->CanonicalGpuVa;
    }
    if(fresh && !touch_device(device,fresh)) return 0;
  }
  for(UINT i=0;i<HELD_COUNT(device);++i) {
    auto *slot=HELD_SLOT(device,i);
#ifdef APPLE_AGX_NATIVE_STAGING
    if (slot->CopyHeld && slot->NativeStagingAddress) {
      ++nativeCount;
      nativeBytes += slot->Bytes;
    }
#endif
    /* EXP1059: upload a CPU-mapped Direct shadow before the GPU uses the
     * surface and drop the map; the next map downloads the GPU result. */
    bool shadow=!download && direct_shadow_slot(slot) && slot->PrivateStaging &&
        ((slot->Mapped && slot->NativeBo && slot->NativeMapRelease) ||
         (!slot->Mapped && slot->UploadMissed));
    /* RC65: an upload-ring slot's snapshot reaches canonical storage by the
     * GPU copy this submission carries. Its later stores stay watched and
     * upload with the next submission, after that copy in GPU order. */
    if(download ? !download_due(slot) :
       (!slot->CopyHeld || (slot->Direct && !shadow) || slot->SystemDirect ||
        slot->UploadRingPending ||
        (cpu_quiet(slot) && (slot->Sync.Valid || slot->DownloadMissed)))) {
      if(slot->CopyHeld && !download) {
        UINT values[4]={(UINT)slot->Token,(UINT)(slot->Token>>32),
            (UINT)slot->Direct|((UINT)slot->SystemDirect<<1)|
            ((UINT)cpu_quiet(slot)<<2)|((UINT)slot->Sync.Valid<<3),
            (UINT)slot->Bytes};
        AdmissionUmdDiagnostic("ddi-slot-skip",S_OK,values,ARRAYSIZE(values));
      }
      continue;
    }
    const int moved=download ?
        download_slot(device,slot,&measured_count,&measured_bytes) :
        upload_slot(device,slot,&measured_count,&measured_bytes);
    if(!moved) {
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
      measure_g4_phase(download ? 6u : 3u,phase_start,measured_count,
          measured_bytes,E_FAIL);
#endif
      return 0;
    }
    if(download) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      slot->GpuWritten=FALSE;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    }
  }
#ifdef APPLE_AGX_NATIVE_STAGING
  if (nativeCount && AdmissionUmdMeasureEnabled()) {
    /* Referenced capacity, not a claim about dirty/copied byte counts. */
    UINT values[4] = {(UINT)download, nativeCount, (UINT)nativeBytes,
        (UINT)(nativeBytes >> 32)};
    AdmissionUmdDiagnostic("native-ring-use", S_OK, values, ARRAYSIZE(values));
  }
#endif
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  measure_g4_phase(download ? 6u : 3u,phase_start,measured_count,
      measured_bytes,S_OK);
#endif
  if(!download) AdmissionUmdGpuvaRetryUploads(device);
  return 1;
}

int AdmissionUmdGpuvaPrepareDirectMap(ADMISSION_UMD_DEVICE *device,
                                      uint64_t token) {
  BYTE *shadow=NULL;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool direct=direct_shadow_slot(slot) && !slot->Mapped && !slot->Transition &&
      !slot->SubmissionHolds;
  bool allocate=direct && !slot->PrivateStaging;
  SIZE_T bytes=direct ? (SIZE_T)((slot->Bytes+0xffffULL)&~0xffffULL) : 0;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!direct) return 1;
  if(allocate) {
    shadow=(BYTE *)VirtualAlloc(NULL,bytes,MEM_COMMIT|MEM_RESERVE,PAGE_READWRITE);
    if(!shadow) return 0;
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    slot=find_slot(device,token);
    if(slot && direct_shadow_slot(slot) && !slot->PrivateStaging) {
      slot->PrivateStaging=shadow;shadow=NULL;
    }
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    if(shadow) {(void)VirtualFree(shadow,0,MEM_RELEASE);return 0;}
  }
  device->CopyBusySpent=0ULL;
  /* No submission used the surface since (it would have uploaded first): the
   * shadow is the newest content. Once it is out, the download below adds what
   * other devices wrote to the chunks that the CPU did not change. */
  if(slot->UploadMissed) {
    if(!upload_presentation_slot(device,slot)) return 0;
    if(slot->UploadMissed) return 1;
    device->CopyBusySpent=0ULL; /* this one must not fail for the upload's waits */
  }
  return download_slot(device,slot,NULL,NULL);
}

int AdmissionUmdGpuvaFinishDirectMap(ADMISSION_UMD_DEVICE *device,
                                     uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool direct=direct_shadow_slot(slot) && slot->PrivateStaging &&
      !slot->Mapped && !slot->Transition;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!direct) return 1;
  device->CopyBusySpent=0ULL;
  return upload_presentation_slot(device,slot);
}

/* EXP1059: a presented Direct surface may carry CPU writes that no
 * submission has uploaded yet; publish them before the present. */
int AdmissionUmdGpuvaPublishDirectMap(ADMISSION_UMD_DEVICE *device,
                                      uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool publish=direct_shadow_slot(slot) && slot->PrivateStaging &&
      !slot->Transition && !slot->SubmissionHolds && !slot->SourceHolds &&
      (slot->Mapped ? slot->NativeBo && slot->NativeMapRelease : slot->UploadMissed);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!publish) return 1;
  device->CopyBusySpent=0ULL;
  return upload_presentation_slot(device,slot);
}

/* EXP995: before the first CPU map of a slot, bring a pending GPU result
 * into its staging. Returns 0 only when that download failed. */
/* M2-f11: a trimmed slot is made resident again before the CPU copies its
 * canonical allocation; the copy escape needs its valid PTEs. */
static int restore_residency(ADMISSION_UMD_DEVICE *device, uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const bool terminal=device->DrawTerminal!=FALSE;
  auto *slot=find_slot(device,token);
  D3DKMT_HANDLE handle=slot && !slot->Resident ? slot->KernelAllocation : 0;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(terminal) return 0;
  device->GpuvaFailure = S_OK;
  /* Resident is an accepted reference; at level 2 its fence may be pending. */
  if(!handle) return AdmissionUmdGpuvaSettlePaging(device,ADMISSION_UMD_SETTLE_RESTORE);
  if(!device->KernelCallbacks->pfnMakeResidentCb) return 0;
  UINT priority=D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  D3DDDI_MAKERESIDENT request={};
  HRESULT hr=residency_request(device,&request,&handle,1u,&priority);
  va_record(device,6u,token,handle,0,request.PagingFenceValue,hr);
  if((FAILED(hr) && hr!=E_PENDING) || request.NumAllocations!=1u) {
    device->GpuvaFailure = FAILED(hr) && hr!=E_PENDING ? hr : E_FAIL;
    /* A hard refusal without accepted paging work is retryable. A malformed
     * success or a returned fence remains uncertain and must retain ownership. */
    if(SUCCEEDED(hr) || hr==E_PENDING || request.PagingFenceValue) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      device->DrawTerminal=TRUE;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    }
    return 0;
  }
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  slot=find_slot(device,token);
  if(slot && slot->KernelAllocation==handle) {
    slot->Resident=TRUE;slot->TrimRecency=device->NextRenderFence+1u;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if((hr==E_PENDING && !request.PagingFenceValue) ||
      (request.PagingFenceValue &&
       !wait_paging_at(device,request.PagingFenceValue,6u,token))) {
    /* Every caller, including private-staging downloads, must retain the
     * uncertainty. Resident records an accepted reference, not a completed
     * fence; a later retry may not use it to bypass this failed wait. */
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    device->DrawTerminal=TRUE;
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    return 0;
  }
  return 1;
}

/* GDI-2: a buffer without a slot has no known mapping: 0. */
int AdmissionUmdGpuvaPresentDestination(ADMISSION_UMD_DEVICE *device,
                                        uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const bool known=find_slot(device,token)!=nullptr;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return known && restore_residency(device,token);
}

/* umd_internal.h. A fence of its own: releases are rare, and may come from
 * several threads and for several contexts. */
HRESULT AdmissionUmdPresentsEnd(ADMISSION_UMD_DEVICE *device, HANDLE context) {
  const D3DDDI_DEVICECALLBACKS *k=device->KernelCallbacks;
  D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 create={};
  const UINT look=100u;
  UINT waited=0u;
  uint64_t one=1u;
  HRESULT hr;
  HANDLE event=CreateEventW(NULL,TRUE,FALSE,NULL);
  if(!event) return E_OUTOFMEMORY;
  create.Info.Type=D3DDDI_MONITORED_FENCE;
  create.Info.MonitoredFence.EngineAffinity=1;
  hr=k->pfnCreateSynchronizationObject2Cb(device->RuntimeDevice.handle,&create);
  const volatile UINT64 *value=(const volatile UINT64 *)
      create.Info.MonitoredFence.FenceValueCPUVirtualAddress;
  if(SUCCEEDED(hr) && (!create.hSyncObject || !value)) hr=E_FAIL;
  if(FAILED(hr)) {
    CloseHandle(event);
    AdmissionUmdDiagnostic("measure-present-end",hr,NULL,0u);
    return hr;
  }
  D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal={};
  signal.ObjectCount=1;signal.ObjectHandleArray=&create.hSyncObject;
  signal.BroadcastContextCount=1;signal.BroadcastContextArray=&context;
  signal.MonitoredFenceValueArray=&one;
  AdmissionUmdKernelEnter(AgxUmdKernelSignal);
  hr=k->pfnSignalSynchronizationObjectFromGpu2Cb(device->RuntimeDevice.handle,&signal);
  AdmissionUmdKernelLeave();
  if(SUCCEEDED(hr) && !*value) {
    D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMCPU wait={};
    wait.ObjectCount=1;wait.ObjectHandleArray=&create.hSyncObject;
    wait.FenceValueArray=&one;wait.hAsyncEvent=event;
    /* A refusal, or an event a removed device never signals: the value, which
     * a removal sets to its maximum, is looked at all the same. */
    (void)k->pfnWaitForSynchronizationObjectFromCpuCb(device->RuntimeDevice.handle,&wait);
    for(;!*value && waited<ADMISSION_UMD_PRESENT_END_MS;waited+=look)
      if(WaitForSingleObject(event,look)!=WAIT_TIMEOUT && !*value) Sleep(look);
  }
  const bool ended=*value!=0u;
  if(SUCCEEDED(hr) && !ended) hr=HRESULT_FROM_WIN32(ERROR_TIMEOUT);
  /* A fence the context may still signal stays until the device goes. */
  if(hr!=HRESULT_FROM_WIN32(ERROR_TIMEOUT)) {
    D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT destroy={};
    destroy.hSyncObject=create.hSyncObject;
    (void)k->pfnDestroySynchronizationObjectCb(device->RuntimeDevice.handle,&destroy);
  }
  CloseHandle(event);
  {
    UINT values[2]={ended?1u:0u,waited};
    AdmissionUmdDiagnostic("measure-present-end",hr,values,ARRAYSIZE(values));
  }
  return hr;
}

/* rc107: the KMD's read-only census of where VidMm currently maps this
 * allocation (APPLE_AGX_G3_NATIVE_QUERY_PLACEMENT_VERSION). It is never a
 * native-readiness proof; the batch refuses it. 0 on transport failure or an
 * older KMD, which refuses the version. */
static int placement_query(ADMISSION_UMD_DEVICE *device, D3DKMT_HANDLE allocation,
                           uint64_t va, uint64_t bytes,
                           APPLE_AGX_G3_NATIVE_QUERY *out) {
  APPLE_AGX_G3_NATIVE_QUERY q = {};
  *out = q;
  if (!device->Adapter || device->Adapter->Magic != ADMISSION_UMD_ADAPTER_MAGIC ||
      !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
      !device->KernelContext || !device->KernelCallbacks->pfnEscapeCb ||
      !allocation || !va || !bytes) return 0;
  q.Magic = APPLE_AGX_G3_NATIVE_QUERY_MAGIC;
  q.Version = APPLE_AGX_G3_NATIVE_QUERY_PLACEMENT_VERSION;
  q.Bytes = sizeof(q);
  q.Allocation = allocation;
  q.GpuVa = va;
  q.AllocationBytes = bytes;
  D3DDDICB_ESCAPE request = {};
  request.hDevice = device->RuntimeDevice.handle;
  request.hContext = device->KernelContext;
  request.pPrivateDriverData = &q;
  request.PrivateDriverDataSize = sizeof(q);
  unsigned wait = AdmissionUmdWaitBegin(AgxWaitPoolMapEscape);
  HRESULT hr = device->KernelCallbacks->pfnEscapeCb(
      device->Adapter->RuntimeAdapter.handle, &request);
  AdmissionUmdWaitEnd(wait);
  const bool known = q.Ready == 1u ? q.Reason == 0u :
      q.Ready == 0u && (q.Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_POOL ||
                        q.Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_RESIDENT ||
                        q.Reason == APPLE_AGX_G3_NATIVE_QUERY_IDENTITY);
  if (FAILED(hr) || q.Magic != APPLE_AGX_G3_NATIVE_QUERY_MAGIC ||
      q.Version != APPLE_AGX_G3_NATIVE_QUERY_PLACEMENT_VERSION ||
      q.Allocation != allocation || q.GpuVa != va || !known) return 0;
  *out = q;
  return 1;
}

/* rc107: drop this slot's residency reference and ask VidMm to page it out
 * now. EXP1124: EvictOnlyIfNecessary=0 is "finished, evict at the first
 * opportunity" (a LOCAL_TO_SYSTEM transfer followed within ~35 ms). */
static HRESULT evict_now(ADMISSION_UMD_DEVICE *device, D3DKMT_HANDLE handle) {
  if (!handle || !device->KernelCallbacks->pfnEvictCb) return E_FAIL;
  D3DDDICB_EVICT evict = {};
  evict.Flags.EvictOnlyIfNecessary = 0u;
  evict.NumAllocations = 1u;
  evict.AllocationList = &handle;
  unsigned wait = AdmissionUmdWaitBegin(AgxWaitEvict);
  HRESULT hr = device->KernelCallbacks->pfnEvictCb(device->RuntimeDevice.handle, &evict);
  AdmissionUmdWaitEnd(wait);
  return hr;
}

/* rc107 (EXP1974, umd_cpu_pool_rehome.h): the slot is a CPU-visible pool
 * canonical allocation that VidMm republished outside the pool while it is
 * still resident (segment-0 system pages; no native leaf can exist there).
 * Page it back in while the pool has room. Returns 1 when the census then
 * finds every page in the pool, 2 when the page-in ran but VidMm placed it
 * outside the pool again (a later round frees more), 0 when the repair does
 * not apply or failed. The caller still runs the complete native proof. A
 * clean MakeResident refusal leaves Resident=FALSE, the ordinary state a
 * later submission or map restores. Accepted work whose completion is
 * unknown sets DrawTerminal, as everywhere else.
 * Receipt measure-cpu-pool-rehome: mode, pass, census reason, pool pages,
 * non-pool pages before; eager-trim slots and MiB; polls | gone << 8;
 * census reason, pool pages, non-pool pages after. */
static int rehome_cpu_pool(ADMISSION_UMD_DEVICE *device, uint64_t token,
                           uint64_t touch_va, UINT mode, UINT pass) {
  ADMISSION_UMD_REHOME_SLOT view = {};
  APPLE_AGX_G3_NATIVE_QUERY q = {};
  D3DKMT_HANDLE handle = 0;
  uint64_t va = 0, bytes = 0, last = 0;
  UINT holds = 0u, trimmed = 0u, polls = 0u;
  bool gone = false;
  UINT values[11] = {mode, pass, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u, 0u};
  char option[2] = {};
  /* Exact 0 restores the pre-rc107 refusal for comparison. */
  if (GetEnvironmentVariableA("APPLE_AGX_CPU_POOL_REHOME", option,
                              sizeof(option)) == 1u && option[0] == '0')
    return 0;
  if (!touch_va || !device->KernelCallbacks->pfnMakeResidentCb) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot = find_slot(device, token);
  if (slot) {
    view.Active = slot->Active; view.Resident = slot->Resident;
    view.Transition = slot->Transition; view.CopyHeld = slot->CopyHeld;
    view.Mapped = slot->Mapped; view.SystemDirect = slot->SystemDirect;
    view.Borrowed = slot->Borrowed; view.Direct = slot->Direct;
    view.PrivateStaging = slot->PrivateStaging != NULL;
#ifdef APPLE_AGX_NATIVE_STAGING
    view.NativeStaging = slot->NativeStagingAddress != NULL;
#endif
    view.KmtResidencyHeld = slot->KmtResidencyHeld;
    view.SubmissionHolds = slot->SubmissionHolds;
    view.SourceHolds = slot->SourceHolds;
    view.KernelAllocation = slot->KernelAllocation;
    view.CanonicalGpuVa = slot->CanonicalGpuVa;
    view.Bytes = slot->Bytes;
    handle = slot->KernelAllocation; va = slot->CanonicalGpuVa;
    bytes = slot->Bytes; last = slot->LastUseFence; holds = slot->SubmissionHolds;
  }
  const bool eligible = slot && !device->DrawTerminal && !device->ScreenClosing &&
      AdmissionUmdRehomeEligible(&view, mode);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if (!eligible || !placement_query(device, handle, va, bytes, &q)) return 0;
  values[2] = q.Reason; values[3] = (UINT)q.Reserved2;
  values[4] = (UINT)(q.Reserved2 >> 32);
  /* Pool-resident pages with a missing leaf, or a foreign page, are not a
   * placement this repair can change. */
  if (q.Ready == 1u || q.Reason == APPLE_AGX_G3_NATIVE_QUERY_IDENTITY) {
    AdmissionUmdDiagnostic("measure-cpu-pool-rehome", E_FAIL, values, ARRAYSIZE(values));
    return 0;
  }
  pool_pressure(device);
  /* Another in-flight submission may still read this allocation. */
  if (mode == ADMISSION_UMD_REHOME_SUBMIT && holds > 1u && last &&
      !wait_object(device, device->RenderSyncObject, last)) return 0;
  const ULONGLONG freed = trim_residency_with(
      device, AdmissionUmdRehomeWant(bytes, pass), &trimmed, true);
  values[5] = trimmed; values[6] = (UINT)(freed >> 20);
  HRESULT hr = evict_now(device, handle);
  if (FAILED(hr)) {
    AdmissionUmdDiagnostic("measure-cpu-pool-rehome", hr, values, ARRAYSIZE(values));
    return 0;
  }
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  slot = find_slot(device, token);
  if (slot && slot->KernelAllocation == handle) slot->Resident = FALSE;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  /* VidMm processes the eviction asynchronously. A MakeResident that
   * arrives first would find the allocation still resident outside the
   * pool and change nothing. A touch lets VidSch schedule the device. */
  for (; polls < ADMISSION_UMD_REHOME_POLLS && !gone; ++polls) {
    if (polls) Sleep(1u);
    if (!touch_device(device, touch_va)) {
      AdmissionUmdDiagnostic("measure-cpu-pool-rehome", device->GpuvaFailure,
                             values, ARRAYSIZE(values));
      return 0;
    }
    if (placement_query(device, handle, va, bytes, &q) && !(q.Reserved2 >> 32))
      gone = true;
  }
  values[7] = polls | (gone ? 0x100u : 0u);
  UINT priority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
  D3DDDI_MAKERESIDENT request = {};
  hr = residency_request(device, &request, &handle, 1u, &priority);
  va_record(device, 6u, token, handle, 0, request.PagingFenceValue, hr);
  if ((FAILED(hr) && hr != E_PENDING) || request.NumAllocations != 1u) {
    device->GpuvaFailure = FAILED(hr) && hr != E_PENDING ? hr : E_FAIL;
    if (SUCCEEDED(hr) || hr == E_PENDING || request.PagingFenceValue) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      device->DrawTerminal = TRUE;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    }
    AdmissionUmdDiagnostic("measure-cpu-pool-rehome", device->GpuvaFailure,
                           values, ARRAYSIZE(values));
    return 0;
  }
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  slot = find_slot(device, token);
  if (slot && slot->KernelAllocation == handle) {
    slot->Resident=TRUE;slot->TrimRecency=device->NextRenderFence+1u;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if ((hr == E_PENDING && !request.PagingFenceValue) ||
      (request.PagingFenceValue &&
       !wait_paging_at(device, request.PagingFenceValue, 7u, token))) {
    AcquireSRWLockExclusive(&device->ScreenBufferLock);
    device->DrawTerminal = TRUE;
    ReleaseSRWLockExclusive(&device->ScreenBufferLock);
    return 0;
  }
  /* Deferred PTE publication (EXP1003) needs one scheduled touch. */
  if (!touch_device(device, touch_va)) return 0;
  const bool counted = placement_query(device, handle, va, bytes, &q) != 0;
  const bool home = counted && q.Ready == 1u;
  values[8] = q.Reason; values[9] = (UINT)q.Reserved2;
  values[10] = (UINT)(q.Reserved2 >> 32);
  AdmissionUmdDiagnostic("measure-cpu-pool-rehome", home ? S_OK : E_OUTOFMEMORY,
                         values, ARRAYSIZE(values));
  if (home) return 1;
  return counted && q.Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_POOL ? 2 : 0;
}

/* T6b: called only after ScreenMapBuffer reserves Transition, and before
 * LockCb. Keep that reservation through paging and pointer publication so
 * trim cannot drop the new reference between MakeResident and Mapped. */
int AdmissionUmdGpuvaRestoreCpuMapResidency(ADMISSION_UMD_DEVICE *device,
                                           uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool valid=slot && slot->SystemDirect && slot->Transition && !slot->Mapped &&
      !slot->CopyHeld && !slot->SubmissionHolds && !slot->SourceHolds &&
      !device->DrawTerminal && !device->ScreenClosing;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!valid) return 0;
  /* DEFER-MAP: MapGpuVirtualAddress allows no access to the allocation
   * before its fence. */
  if(!settle_paging(device,ADMISSION_UMD_SETTLE_CPU_MAP,token)) return 0;
  /* restore_residency owns accepted-work uncertainty. A clean budget
   * refusal has no paging reference to retain and must not poison the device. */
  return restore_residency(device,token);
}

/* APPLE_AGX_D3D12_LOCK2=2: 1 when the pool proof of this map may wait for the
 * first submission. The CPU pointer is good without it: VidMm maps the CPU view
 * wherever the pages are. native_held_ready proves every buffer of a submission
 * again, with one touch for all that are not published yet. What the map-time
 * proof adds is its retries, so a buffer that already lies outside the pool, or
 * that cannot be asked about, is proved at the map, and every buffer once the
 * pool was short (pool_pressure). pfnLock2Cb stays in use. No wait here. */
int AdmissionUmdGpuvaDeferCpuPoolMap(ADMISSION_UMD_DEVICE *device,
                                     uint64_t token) {
  APPLE_AGX_G3_NATIVE_QUERY q = {};
  D3DKMT_HANDLE allocation = 0;
  uint64_t va = 0, bytes = 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const auto *slot = find_slot(device, token);
  if (device->DirectCpuPool && !device->DrawTerminal && !device->ScreenClosing && !device->PoolPressure &&
      slot && slot->Active && slot->SystemDirect && slot->Transition && slot->Resident) {
    allocation = slot->KernelAllocation;
    va = slot->CanonicalGpuVa;
    bytes = slot->Bytes;
  }
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if (!allocation || !placement_query(device, allocation, va, bytes, &q)) return 0;
  if ((q.Reserved2 >> 32) != 0u) pool_pressure(device);
  if ((q.Reserved2 >> 32) != 0u ||
      !(q.Ready == 1u || q.Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_RESIDENT)) return 0;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  auto *mapped = find_slot(device, token);
  if (mapped) mapped->ProofDeferred = TRUE;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  device->GpuvaFailure = S_OK;
  return mapped != NULL;
}

/* RC25: called with a successful canonical CPU lock, before publishing its
 * pointer. A residency reference alone does not establish native placement.
 * v2 proves every original/native page is in the pool; old KMDs refuse v2.
 * No GPU access or physical mapping is performed by this query. */
int AdmissionUmdGpuvaValidateCpuPoolMap(ADMISSION_UMD_DEVICE *device,
                                      uint64_t token) {
  APPLE_AGX_G3_NATIVE_QUERY identity = {};
  device->GpuvaFailure = E_FAIL;
  if (!device->Adapter || device->Adapter->Magic != ADMISSION_UMD_ADAPTER_MAGIC ||
      !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
      !device->KernelContext || !device->KernelCallbacks->pfnEscapeCb) return 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const auto *slot = find_slot(device, token);
  bool valid = device->DirectCpuPool && slot && slot->Active && slot->SystemDirect &&
      slot->Transition && slot->Resident && !slot->Mapped && !slot->PrivateStaging &&
      !slot->Borrowed && !slot->CopyHeld && !slot->SubmissionHolds && !slot->SourceHolds &&
      slot->KernelAllocation && slot->CanonicalGpuVa && slot->Bytes &&
      !device->DrawTerminal && !device->ScreenClosing;
  if (valid) {
    identity.Magic = APPLE_AGX_G3_NATIVE_QUERY_MAGIC;
    identity.Version = APPLE_AGX_G3_NATIVE_QUERY_POOL_VERSION;
    identity.Reserved = APPLE_AGX_G3_NATIVE_QUERY_POOL_ONLY;
    identity.Bytes = sizeof(identity);
    identity.Allocation = slot->KernelAllocation;
    identity.GpuVa = slot->CanonicalGpuVa;
    identity.AllocationBytes = slot->Bytes;
    identity.Write = (slot->Flags & AppleAgxWin32BufferGpuWrite) != 0u;
  }
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if (!valid) return 0;
  /* Lock can rotate placement. Flush deferred paging once even if the old
   * graph still looks valid: a pre-Lock pool proof must not authenticate the
   * new CPU mapping. The existing touch is CPU-only and its fence is waited. */
  /* touch_device distinguishes clean refusal from accepted-work uncertainty.
   * A clean refusal can unlock and retry the map without losing the device.
   * The touch is waited for with the owner's lock held, behind every submission
   * in flight: the thread of the spares refuses then and maps later. */
  if (device->WaitOutside && device->WaitOutside(-1) && !AdmissionUmdGpuvaRenderIdle(device)) {
    device->GpuvaFailure = HRESULT_FROM_WIN32(ERROR_BUSY);
    return 0;
  }
  if (!touch_device(device, identity.GpuVa)) return 0;
  APPLE_AGX_G3_NATIVE_QUERY q = identity;
  HRESULT hr = E_FAIL;
  for (UINT pass = 0u;; ++pass) {
    q = identity;
    D3DDDICB_ESCAPE request = {};
    request.hDevice = device->RuntimeDevice.handle;
    request.hContext = device->KernelContext;
    request.pPrivateDriverData = &q;
    request.PrivateDriverDataSize = sizeof(q);
    unsigned wait_pfnEscapeCb_3=AdmissionUmdWaitBegin(AgxWaitPoolMapEscape);
    hr = device->KernelCallbacks->pfnEscapeCb(
        device->Adapter->RuntimeAdapter.handle, &request);
    AdmissionUmdWaitEnd(wait_pfnEscapeCb_3);
    if (SUCCEEDED(hr) && q.Ready == 1u) {
      device->GpuvaFailure = S_OK;
      return 1;
    }
    /* rc107 (EXP1974): VidMm placed this CPU-visible allocation outside the
     * pool, typically at creation into a full segment 3. Page it back in
     * under the same lock and Transition, then repeat the full pool proof. */
    if (!SUCCEEDED(hr) || pass >= ADMISSION_UMD_REHOME_ROUNDS ||
        (q.Reason != APPLE_AGX_G3_NATIVE_QUERY_NOT_POOL &&
         q.Reason != AppleAgxG3WalkLeafAbsent &&
         q.Reason != AppleAgxG3WalkLeafNotPublished) ||
        !rehome_cpu_pool(device, token, identity.GpuVa,
                         ADMISSION_UMD_REHOME_MAP, pass))
      break;
  }
  if (device->DrawTerminal) return 0;
  device->GpuvaFailure = FAILED(hr) ? hr :
      (q.Reason == APPLE_AGX_G3_NATIVE_QUERY_NOT_POOL ||
       q.Reason == AppleAgxG3WalkLeafAbsent ||
       q.Reason == AppleAgxG3WalkLeafNotPublished) ? E_OUTOFMEMORY : E_FAIL;
  UINT values[4] = {q.Allocation, q.Reason, (UINT)q.FailedVa,
      (UINT)(q.FailedVa >> 32)};
  AdmissionUmdDiagnostic("reject-cpu-pool-map", device->GpuvaFailure,
      values, ARRAYSIZE(values));
  return 0;
}

/* No submission of this device is unfinished. The low half of the fences is
 * enough and is read whole on x86 too; a removed device is not idle. */
int AdmissionUmdGpuvaRenderIdle(const ADMISSION_UMD_DEVICE *device) {
  if (!device->RenderFenceAddress) return device->NextRenderFence == 0u;
  const UINT completed = *(const volatile UINT *)device->RenderFenceAddress;
  return (int)(completed - (UINT)device->NextRenderFence) >= 0;
}

int AdmissionUmdGpuvaPrepareCpuMap(ADMISSION_UMD_DEVICE *device,uint64_t token) {
  AcquireSRWLockShared(&device->ScreenBufferLock);
  auto *slot=find_slot(device,token);
  bool pending=slot && !slot->Direct && !slot->SystemDirect && !slot->Mapped && !slot->Transition &&
      !slot->SubmissionHolds && slot->GpuWritten;
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  if(!pending) return 1;
  if(!restore_residency(device,token)) return 0;
  device->CopyBusySpent=0ULL;
  if(!download_slot(device,slot,NULL,NULL)) return 0;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  slot->GpuWritten=FALSE;
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  return 1;
}

static int signal_render(ADMISSION_UMD_DEVICE *device,uint64_t next) {
  D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal={};
  D3DKMT_HANDLE object=device->RenderSyncObject;
  HANDLE context_handle=device->KernelContext;
  signal.ObjectCount=1;signal.ObjectHandleArray=&object;
  signal.BroadcastContextCount=1;signal.BroadcastContextArray=&context_handle;
  signal.MonitoredFenceValueArray=&next;
  AdmissionUmdKernelEnter(AgxUmdKernelSignal);
  HRESULT result=device->KernelCallbacks->pfnSignalSynchronizationObjectFromGpu2Cb(
      device->RuntimeDevice.handle,&signal);
  AdmissionUmdKernelLeave();
  AdmissionUmdDiagnostic("g4-signal-render-fence",result,NULL,0u);
  return SUCCEEDED(result);
}

/* EXP985: record which held slots this submission writes (render targets and
 * depth/stencil named by the winsys). Only these are downloaded afterwards. */
static int mark_written(ADMISSION_UMD_DEVICE *device, const uint64_t *written,
                        unsigned written_count) {
  int ok=1;
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  for(unsigned i=0;i<written_count && ok;++i) {
    auto *slot=find_slot(device,written[i]);
    if(!slot || slot->Transition || !slot->CopyHeld) ok=0;
    /* RC65: the upload-ring copy stores bytes the staging already holds;
     * downloading them could only erase newer CPU stores. */
    else if(!slot->UploadRingPending) slot->GpuWritten=TRUE;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  return ok;
}

/* EXP1082: whether completing the submission now held downloads anything a
 * CPU or another device may read. */
static bool completion_needs_download(ADMISSION_UMD_DEVICE *device) {
  bool due=false;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  for(UINT i=0;i<HELD_COUNT(device) && !due;++i)
    due=download_due(HELD_SLOT(device,i));
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return due;
}

/* EXP1082: completion work of the queued job: wait for its fence, then
 * download the GPU-written CPU-visible slots it still holds. Runs once,
 * before any wait for that fence returns; a failure is terminal for the
 * device. It calls no runtime GPU-signal callback: it may run inside the
 * device's destruction (EXP1066: D3D11 crashed in
 * SignalSynchronizationObjectFromGpu2CB there). */
static int complete_render(ADMISSION_UMD_DEVICE *device) {
  uint64_t internal=device->PendingRenderFence;
  if(!internal) return 1;
  device->PendingRenderFence=0;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER wait_start;
  (void)QueryPerformanceCounter(&wait_start);
#endif
  int waited=wait_object(device,device->RenderSyncObject,internal);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  measure_g4_phase(5u,wait_start,device->PendingRenderSequence,0u,
      waited ? S_OK : E_FAIL);
#endif
  if(!waited || !transfer_held(device,true)) {
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    device->FrameSubmitStatus = E_FAIL;
#endif
    device->DrawTerminal=TRUE;return 0;
  }
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  device->FrameCompletedFence = internal;
#endif
  return 1;
}

/* EXP1080/EXP1081: DWM spent ~12 ms of every ~55 ms frame waiting inside
 * submit() for each job (1.7 ms x ~8 submissions) while its CPU work for the
 * next batch ran only afterwards. Return once the job and its fence signal
 * are queued when its completion downloads nothing: the winsys keeps the
 * submission held and retires it (wait_render) before the next submission
 * or a CPU access, so the GPU runs while the CPU builds the next batch. A
 * job that wrote a CPU-visible slot still completes here, so that slot's
 * staging is current when submit() returns, as before. */
static int finish_submission(ADMISSION_UMD_DEVICE *device,uint64_t internal,
                             UINT sequence,uint64_t *fence) {
  if(!completion_needs_download(device)) {
    device->PendingRenderFence=internal;
    device->PendingRenderSequence=sequence;
    device->NextRenderFence=internal;
    *fence=internal;
    return 1;
  }
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER wait_start;
  (void)QueryPerformanceCounter(&wait_start);
#endif
  int waited=wait_object(device,device->RenderSyncObject,internal);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  measure_g4_phase(5u,wait_start,sequence,0u,waited ? S_OK : E_FAIL);
#endif
  if(!waited || !transfer_held(device,true) ||
     !signal_render(device,internal+1)) {
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    device->FrameSubmitStatus = E_FAIL;
#endif
    device->DrawTerminal=TRUE;return 2;
  }
  device->NextRenderFence=internal+1;
  *fence=internal+1;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  device->FrameCompletedFence = internal;
#endif
  return 1;
}

/* The CopyHeld set is exactly the current batch's residency set, including
 * descriptor resources and pool BOs. Its SubmissionHolds keep trim from
 * releasing residency between this read-only KMD proof and submit/retirement.
 * Run after uploads, which may replace a canonical allocation. The DMA
 * envelope is read by the CPU parser, so it needs logical, not native, backing.
 * Its own logical checks remain in the KMD submit path. */
static int native_held_ready(ADMISSION_UMD_DEVICE *device, uint64_t command_va) {
  if (device->DrawTerminal || !device->Adapter ||
      device->Adapter->Magic != ADMISSION_UMD_ADAPTER_MAGIC ||
      !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
      !device->KernelCallbacks->pfnEscapeCb) return 0;
  device->GpuvaFailure = E_FAIL;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  const UINT capacity = HELD_COUNT(device);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  /* One escape carries at most BATCH_MAX entries: a larger set goes in
   * several, each a header with its entries. Every entry is proved by itself,
   * and the set is ready only after the last part. */
  static constexpr UINT part = APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAX;
  static constexpr size_t part_bytes = sizeof(APPLE_AGX_G3_NATIVE_QUERY_BATCH) +
      part * sizeof(APPLE_AGX_G3_NATIVE_QUERY);
  const size_t bytes = (capacity / part + 1u) * sizeof(APPLE_AGX_G3_NATIVE_QUERY_BATCH) +
      (size_t)capacity * sizeof(APPLE_AGX_G3_NATIVE_QUERY);
  auto *wire = (unsigned char *)HeapAlloc(
      GetProcessHeap(), HEAP_ZERO_MEMORY, bytes + (size_t)capacity * sizeof(UINT));
  if (!wire) { device->GpuvaFailure = E_OUTOFMEMORY; return 0; }
  const auto header = [wire](UINT i) {
    return (APPLE_AGX_G3_NATIVE_QUERY_BATCH *)(wire + i / part * part_bytes);
  };
  const auto entry = [header](UINT i) {
    return (APPLE_AGX_G3_NATIVE_QUERY *)(header(i) + 1) + i % part;
  };
  auto *indices = (UINT *)(wire + bytes);
  int ready = 0;
  unsigned rehomes = 0u, read_only_marks = 0u;
  /* A map whose proof was left to this submission brings its own repairs. */
  unsigned rounds = ADMISSION_UMD_REHOME_ROUNDS;
  bool counted = false;
  for (unsigned attempt = 0u; attempt < 2u + rounds; ++attempt) {
    UINT total = 0u;
    bool valid = true;
    AcquireSRWLockShared(&device->ScreenBufferLock);
    const UINT limit = HELD_COUNT(device);
    if (limit > capacity) valid = false;
    for (UINT i = 0u; valid && i < limit; ++i) {
      const auto *slot = HELD_SLOT(device, i);
      if (!slot->CopyHeld || slot->CanonicalGpuVa == command_va) continue;
      if (!slot->Active || slot->Transition || !slot->SubmissionHolds ||
          !slot->KernelAllocation || !slot->CanonicalGpuVa || !slot->Bytes) {
        valid = false;
        break;
      }
      if (!counted && slot->ProofDeferred) rounds += ADMISSION_UMD_REHOME_ROUNDS;
      indices[total] = device->ScreenBuffers.Held.Items[i];
      auto *q = entry(total++);
      *q = {};
      q->Magic = APPLE_AGX_G3_NATIVE_QUERY_MAGIC;
      q->Version = APPLE_AGX_G3_NATIVE_QUERY_CACHED_VERSION;
      q->Bytes = sizeof(*q);
      q->Allocation = slot->KernelAllocation;
      q->GpuVa = slot->CanonicalGpuVa;
      q->AllocationBytes = slot->Bytes;
      q->Write = (slot->Flags & AppleAgxWin32BufferGpuWrite) != 0u;
      q->Reserved2 = slot->NativeReadyToken;
    }
    ReleaseSRWLockShared(&device->ScreenBufferLock);
    counted = true;
    if (!valid) break;
    if (!total) { ready = 1; break; }
    HRESULT hr = S_OK;
    UINT proved = 0u, hits = 0u, proofs = 0u;
    APPLE_AGX_G3_NATIVE_QUERY_BATCH *batch;
    for (;;) {
      batch = header(proved);
      *batch = {};
      batch->Magic = APPLE_AGX_G3_NATIVE_QUERY_BATCH_MAGIC;
      batch->Version = APPLE_AGX_G3_NATIVE_QUERY_BATCH_CACHED_VERSION;
      batch->Count = total - proved < part ? total - proved : part;
      batch->Bytes = (UINT)(sizeof(*batch) +
          batch->Count * sizeof(APPLE_AGX_G3_NATIVE_QUERY));
      D3DDDICB_ESCAPE request = {};
      request.hDevice = device->RuntimeDevice.handle;
      request.hContext = device->KernelContext;
      request.pPrivateDriverData = batch;
      request.PrivateDriverDataSize = batch->Bytes;
      unsigned wait = AdmissionUmdWaitBegin(AgxWaitNativeReadyEscape);
      hr = device->KernelCallbacks->pfnEscapeCb(
          device->Adapter->RuntimeAdapter.handle, &request);
      AdmissionUmdWaitEnd(wait);
      if (FAILED(hr) || batch->Ready != 1u) break;
      hits += batch->Reserved[0]; proofs += batch->Reserved[1];
      proved += batch->Count;
      if (proved == total) break;
    }
    if (proved == total) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      for (UINT i = 0u; i < total; ++i) {
        auto *slot = &device->ScreenBuffers[indices[i]];
        const auto *q = entry(i);
        if (slot->Active && !slot->Transition && slot->CopyHeld &&
            slot->SubmissionHolds && slot->KernelAllocation == q->Allocation &&
            slot->CanonicalGpuVa == q->GpuVa) {
          slot->NativeReadyToken = q->Reserved2;
          slot->ProofDeferred = FALSE;
        }
      }
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      if (AdmissionUmdMeasureEnabled()) {
        UINT values[3] = {total, hits, proofs};
        AdmissionUmdDiagnostic("measure-native-ready-cache", S_OK, values, ARRAYSIZE(values));
      }
      ready = 1; break;
    }
    const bool valid_failure = batch->Ready == 0u &&
        batch->FailedIndex < batch->Count;
    const UINT failed_index = proved + (valid_failure ? batch->FailedIndex : 0u);
    const auto *q = entry(failed_index);
    /* EXP2208: the device opened this allocation read-only
     * (DxgkDdiOpenAllocation Flags.ReadOnly, e.g. DWM's view of a GDI
     * redirection surface), so the D3D runtime never lets it be written; the
     * write capability came from the adoption flags. Drop it for this slot
     * (its maps, proofs and downloads stay read-only) and prove the whole
     * held set again, at most once per slot and without using an attempt. */
    if (SUCCEEDED(hr) && valid_failure && q->Ready == 0u && q->Write &&
        q->Reason == APPLE_AGX_G3_NATIVE_QUERY_READ_ONLY &&
        read_only_marks < total) {
      AcquireSRWLockExclusive(&device->ScreenBufferLock);
      auto *slot = &device->ScreenBuffers[indices[failed_index]];
      const bool same = slot->Active && !slot->Transition && slot->CopyHeld &&
          slot->KernelAllocation == q->Allocation && slot->CanonicalGpuVa == q->GpuVa;
      if (same) slot->Flags &= ~(UINT)AppleAgxWin32BufferGpuWrite;
      ReleaseSRWLockExclusive(&device->ScreenBufferLock);
      if (!same) break;
      ++read_only_marks;
      --attempt;
      continue;
    }
    const bool missing = valid_failure && q->Ready == 0u &&
        q->FailedVa >= q->GpuVa && q->FailedVa - q->GpuVa < q->AllocationBytes &&
        (q->Reason == AppleAgxG3WalkNoRoot || q->Reason == AppleAgxG3WalkNoTable ||
         q->Reason == AppleAgxG3WalkLeafAbsent ||
         q->Reason == AppleAgxG3WalkLeafNotPublished ||
         q->Reason == AppleAgxG3WalkTailShort);
    if (SUCCEEDED(hr) && missing && attempt == 0u) {
      /* Deferred paging is not necessarily published at MakeResident's
       * fence. Schedule at most one CPU-only touch, then rebuild and prove
       * the ENTIRE held set, including entries preceding the failed entry.
       * Holds stay owned throughout; KMD must validate every hint again.
       * This cannot repair incompatible physical backing. Identity, transport
       * and malformed-response failures are not deferred publication. */
      if (!touch_device(device, command_va)) break;
      continue;
    }
    if (SUCCEEDED(hr) && missing && attempt != 0u &&
        rehomes < rounds) {
      /* rc107 (EXP1974): still missing after the scheduling touch. A held
       * CPU-visible pool allocation that VidMm republished outside the pool
       * is paged back in (bounded); then the whole set is proved again. */
      uint64_t token = 0u;
      AcquireSRWLockShared(&device->ScreenBufferLock);
      const auto *failed = &device->ScreenBuffers[indices[failed_index]];
      if (failed->KernelAllocation == q->Allocation &&
          failed->CanonicalGpuVa == q->GpuVa) token = failed->Token;
      ReleaseSRWLockShared(&device->ScreenBufferLock);
      /* 1: back in the pool; 2: placed outside again, the next round
       * frees more idle residency. Either way prove everything again. */
      if (token && rehome_cpu_pool(device, token, command_va,
                                   ADMISSION_UMD_REHOME_SUBMIT,
                                   rehomes++ % ADMISSION_UMD_REHOME_ROUNDS))
        continue;
      if (device->DrawTerminal) break;
    }
    UINT values[9] = {q->Allocation, (UINT)q->GpuVa, (UINT)(q->GpuVa >> 32),
        (UINT)q->AllocationBytes, (UINT)(q->AllocationBytes >> 32), q->Write,
        q->Reason, (UINT)q->FailedVa, (UINT)(q->FailedVa >> 32)};
    /* Callback/identity/translation failure is not memory pressure. */
    device->GpuvaFailure = FAILED(hr) ? hr :
        (missing && (q->Reason == AppleAgxG3WalkLeafAbsent ||
                     q->Reason == AppleAgxG3WalkLeafNotPublished)) ? E_OUTOFMEMORY : E_FAIL;
    AdmissionUmdDiagnostic("reject-native-allocation", device->GpuvaFailure,
        values, ARRAYSIZE(values));
    break;
  }
  HeapFree(GetProcessHeap(), 0, wire);
  if (ready) device->GpuvaFailure = S_OK;
  return ready;
}

/* A malformed AGX4 envelope is an application-device failure, not a
 * scheduled DMA. Prove it through a fallible escape after residency/upload;
 * keep the ordinary submit/BeginJob validation for changes after this check.
 *
 * native_held_ready leaves the command buffer out of its proof, so a new one
 * can still have the invalid entries of its Map: VidMm writes the entries of
 * a new residency only when the device is scheduled next (touch_device). If
 * nothing else needed a touch, the envelope is refused here, render or
 * compute. A held command buffer then gets one touch, and the whole held set
 * and the envelope are proven again. Once: the touch returns after its packet
 * was scheduled and completed, so a second one has nothing to add. No other
 * refusal is retried. Receipt measure-envelope-publish: command VA lo/hi,
 * bytes, whether the second check passed; then the entries before the touch
 * (placement_query): reason, valid pages in the pool, valid pages elsewhere. */
static D3DKMT_HANDLE unpublished_envelope(ADMISSION_UMD_DEVICE *device,
    const APPLE_AGX_G4_PREFLIGHT *q, uint64_t *slot_bytes) {
  if (q->Ready || q->ParseResult != AppleAgxG4ParseUnmapped ||
      q->Failure.Subsite != AppleAgxG4FailureAccess ||
      q->Failure.Kind != AppleAgxG4AccessCpuEnvelope || q->Failure.Write ||
      q->Failure.Va != q->CommandVa || q->Failure.Bytes != q->CommandBytes) return 0;
  D3DKMT_HANDLE handle = 0;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  for (UINT i = 0u; !handle && i < HELD_COUNT(device); ++i) {
    const auto *slot = HELD_SLOT(device, i);
    if (slot->CanonicalGpuVa == q->CommandVa && slot->Active &&
        !slot->Transition && slot->CopyHeld && slot->SubmissionHolds &&
        q->CommandBytes <= slot->Bytes) {
      handle = slot->KernelAllocation;
      *slot_bytes = slot->Bytes;
    }
  }
  ReleaseSRWLockShared(&device->ScreenBufferLock);
  return handle;
}

static int g4_preflight(ADMISSION_UMD_DEVICE *device, uint64_t va,
    uint32_t bytes, const void *private_data, uint32_t private_bytes) {
  if (!private_data || !private_bytes ||
      private_bytes > APPLE_AGX_G4_PREFLIGHT_PRIVATE_MAX ||
      !device->KernelCallbacks->pfnEscapeCb) {
    device->GpuvaFailure = E_FAIL;
    return 0;
  }
  auto *q = (APPLE_AGX_G4_PREFLIGHT *)HeapAlloc(GetProcessHeap(),
      HEAP_ZERO_MEMORY, sizeof(APPLE_AGX_G4_PREFLIGHT));
  if (!q) { device->GpuvaFailure = E_OUTOFMEMORY; return 0; }
  q->Magic = APPLE_AGX_G4_PREFLIGHT_MAGIC;
  q->Version = APPLE_AGX_G4_PREFLIGHT_VERSION;
  q->Bytes = sizeof(*q);
  q->CommandVa = va; q->CommandBytes = bytes; q->PrivateBytes = private_bytes;
  memcpy(q->Private, private_data, private_bytes);
  D3DDDICB_ESCAPE request = {};
  request.hDevice = device->RuntimeDevice.handle;
  request.hContext = device->KernelContext;
  request.pPrivateDriverData = q;
  request.PrivateDriverDataSize = sizeof(*q);
  HRESULT hr = S_OK;
  int ready = 0;
  bool touched = false;
  UINT published[7] = {(UINT)va, (UINT)(va >> 32), bytes};
  for (;;) {
    hr = device->KernelCallbacks->pfnEscapeCb(
        device->Adapter->RuntimeAdapter.handle, &request);
    ready = SUCCEEDED(hr) && q->Ready == 1u && q->Status == 0u &&
        q->ParseResult == AppleAgxG4ParseOk;
    if (ready || touched || FAILED(hr)) break;
    uint64_t slot_bytes = 0;
    const D3DKMT_HANDLE handle = unpublished_envelope(device, q, &slot_bytes);
    if (!handle) break;
    APPLE_AGX_G3_NATIVE_QUERY placement;
    published[4] = ~0u; /* no answer */
    if (placement_query(device, handle, va, slot_bytes, &placement)) {
      published[4] = placement.Reason;
      published[5] = (UINT)placement.Reserved2;
      published[6] = (UINT)(placement.Reserved2 >> 32);
    }
    touched = true;
    if (!touch_device(device, va) || !native_held_ready(device, va)) {
      AdmissionUmdDiagnostic("measure-envelope-publish", E_FAIL,
          published, ARRAYSIZE(published));
      HeapFree(GetProcessHeap(), 0, q); /* GpuvaFailure is theirs. */
      return 0;
    }
    /* The KMD takes only a request with empty results. */
    q->Ready = q->Status = q->ParseResult = 0u;
    q->Failure = {};
  }
  if (touched) {
    published[3] = (UINT)ready;
    AdmissionUmdDiagnostic("measure-envelope-publish", ready ? S_OK : E_FAIL,
        published, ARRAYSIZE(published));
  }
  if (!ready) {
    device->GpuvaFailure = FAILED(hr) ? hr : E_FAIL;
    UINT values[] = {q->Status, q->ParseResult, q->Failure.Subsite,
        q->Failure.Kind, q->Failure.Ordinal, (UINT)q->Failure.Va,
        (UINT)(q->Failure.Va >> 32), q->Failure.Bytes, q->Failure.Write};
    AdmissionUmdDiagnostic("reject-native-envelope", device->GpuvaFailure,
        values, ARRAYSIZE(values));
  }
  HeapFree(GetProcessHeap(), 0, q);
  return ready;
}

/* EXP2210 receipt-only: measure-umd-submit, one row per SubmitCommandCb.
 * Host replays that compile submit() alone leave it out. */
#define ADMISSION_UMD_SUBMIT_RECEIPT_ON 1
#if defined(ADMISSION_UMD_SUBMIT_RECEIPT_ON)
/* {version, RenderCBSequence, command VA lo/hi, DMA bytes, private bytes,
 *  private header words 0 (magic) and 1 (version | header bytes << 16),
 *  written count, SubmitCommandCb result, QPC before lo/hi, QPC after
 *  lo/hi, render fence this submission will signal lo/hi, wait serial,
 *  wait us since the previous submission on this thread (InflightSlot,
 *  QueryWriters, Flush, BatchPoll, RenderFence, NativeReadyEscape;
 *  inclusive), wait flags}. The KMD completion stream joins it by command
 *  VA (measure-gpu-completion). Only with diagnostics measuring. */
static void submit_receipt(ADMISSION_UMD_DEVICE *device, uint64_t va,
    uint32_t bytes, const void *private_data, uint32_t private_bytes,
    unsigned written_count, UINT sequence, HRESULT result,
    LONGLONG before, LONGLONG after) {
  UINT values[24] = {};
  UINT header[2] = {};
  if (private_data && private_bytes >= sizeof(header))
    memcpy(header, private_data, sizeof(header));
  const uint64_t internal = device->NextRenderFence + 1u;
  values[0] = 1u; values[1] = sequence;
  values[2] = (UINT)va; values[3] = (UINT)(va >> 32);
  values[4] = bytes; values[5] = private_bytes;
  values[6] = header[0]; values[7] = header[1];
  values[8] = written_count; values[9] = (UINT)result;
  values[10] = (UINT)before; values[11] = (UINT)((ULONGLONG)before >> 32);
  values[12] = (UINT)after; values[13] = (UINT)((ULONGLONG)after >> 32);
  values[14] = (UINT)internal; values[15] = (UINT)(internal >> 32);
  values[23] = AdmissionUmdWaitSubmitDelta(&values[16], &values[17]);
  AdmissionUmdDiagnostic("measure-umd-submit", result, values, ARRAYSIZE(values));
}
#endif

/* `written` names every GPU-written slot (mark_written), at most the
 * submission's references (AgxWin32GpuvaSubmit); only the direct displayable
 * ones become WrittenPrimaries, which D3DDDI_MAX_WRITTEN_PRIMARIES bounds. */
static int submit(void *context, const uint64_t *written,
                  unsigned written_count, uint64_t va, uint32_t bytes,
                  const void *private_data, uint32_t private_bytes,
                  uint64_t *fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  D3DDDICB_SUBMITCOMMAND request = {};
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  D3DKMT_HANDLE trackedAllocation = 0u;
  ULONGLONG trackedVa = 0ULL;
#endif
  if (!device || !fence || !device->KernelContext ||
      !device->RenderSyncObject || !device->KernelCallbacks ||
      !device->KernelCallbacks->pfnSubmitCommandCb ||
      !device->KernelCallbacks->pfnSignalSynchronizationObjectFromGpu2Cb ||
      device->NextRenderFence > UINT64_MAX - 2 ||
      (written_count && !written)) return 0;
  /* DEFER-MAP: before the uploads, the native proof, the preflight and the
   * submission itself. 2: make_resident already holds this set. */
  if (!AdmissionUmdGpuvaSettlePaging(device, ADMISSION_UMD_SETTLE_SUBMIT)) return 2;
  AcquireSRWLockShared(&device->ScreenBufferLock);
  for (unsigned i = 0; i < written_count; ++i) {
    const auto *slot = find_slot(device, written[i]);
    if (!slot || slot->Transition || !slot->CopyHeld || !slot->KernelAllocation) {
      ReleaseSRWLockShared(&device->ScreenBufferLock);
      return 0;
    }
    if (slot->Direct && slot->WrittenPrimary) {
      UINT index;
      for (index=0u; index<request.NumPrimaries; ++index)
        if (request.WrittenPrimaries[index]==slot->KernelAllocation) break;
      if (index==request.NumPrimaries) {
        if (request.NumPrimaries==D3DDDI_MAX_WRITTEN_PRIMARIES) {
          ReleaseSRWLockShared(&device->ScreenBufferLock);
          return 0;
        }
        request.WrittenPrimaries[request.NumPrimaries++]=slot->KernelAllocation;
      }
    }
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    if (i == 0u) {
      trackedAllocation = slot->KernelAllocation;
      trackedVa = slot->CanonicalGpuVa;
    }
#endif
    /* Direct displayable BOs are GPU write targets. VidSch must know their
     * allocation handles before it schedules a flip of either surface. */
  }
  ReleaseSRWLockShared(&device->ScreenBufferLock);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (trackedAllocation != 0u)
    (void)AdmissionUmdGpuvaFrameArm(device, trackedAllocation, trackedVa);
#endif
  {
    UINT values[10]={written_count,0u,0u,0u,0u,0u,0u,0u,0u,0u};
    for(unsigned i=0;i<written_count && i<4u;++i) {
      values[1u+2u*i]=(UINT)written[i];values[2u+2u*i]=(UINT)(written[i]>>32);
    }
    values[9]=bytes;
    AdmissionUmdDiagnostic("ddi-submit",S_OK,values,ARRAYSIZE(values));
  }
  if(!mark_written(device,written,written_count) || !transfer_held(device,false)) {
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    device->FrameSubmitStatus = E_FAIL;
#endif
    return device->DrawTerminal ? 2 : 0;
  }
  if (!native_held_ready(device, va)) return device->DrawTerminal ? 2 : 0;
  /* 2 only when its touch was accepted and never seen to complete; otherwise
   * no DMA was scheduled. */
  if (!g4_preflight(device, va, bytes, private_data, private_bytes))
    return device->DrawTerminal ? 2 : 0;
  request.Commands = va;
  request.CommandLength = bytes;
  request.BroadcastContextCount = 1;
  request.BroadcastContext[0] = device->KernelContext;
  request.pPrivateDriverData = (void *)private_data;
  request.PrivateDriverDataSize = private_bytes;
  request.RenderCBSequence = (UINT)InterlockedIncrement(&device->RenderCbSequence);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  LARGE_INTEGER submit_start;
  (void)QueryPerformanceCounter(&submit_start);
#endif
  AcquireSRWLockShared(&device->ScreenBufferLock);
  watch_slots(device,3u,NULL,0,NULL,0,request.RenderCBSequence,S_OK);
  ReleaseSRWLockShared(&device->ScreenBufferLock);
#if defined(ADMISSION_UMD_SUBMIT_RECEIPT_ON)
  const bool submit_measured = AdmissionUmdMeasureEnabled() != 0;
  LARGE_INTEGER submit_before = {}, submit_after = {};
  if (submit_measured) (void)QueryPerformanceCounter(&submit_before);
#endif
  unsigned wait_pfnSubmitCommandCb_2=AdmissionUmdWaitBegin(AgxWaitSubmit);
  HRESULT submit_result = device->KernelCallbacks->pfnSubmitCommandCb(
      device->RuntimeDevice.handle, &request);
  AdmissionUmdWaitEnd(wait_pfnSubmitCommandCb_2);
#if defined(ADMISSION_UMD_SUBMIT_RECEIPT_ON)
  if (submit_measured) {
    (void)QueryPerformanceCounter(&submit_after);
    submit_receipt(device, va, bytes, private_data, private_bytes, written_count,
                   request.RenderCBSequence, submit_result,
                   submit_before.QuadPart, submit_after.QuadPart);
  }
#endif
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  measure_g4_phase(4u,submit_start,request.RenderCBSequence,bytes,submit_result);
#endif
  UINT submit_values[4] = {request.CommandLength,
      request.PrivateDriverDataSize, request.NumPrimaries,
      request.RenderCBSequence};
  AdmissionUmdDiagnostic("g4-submit-command-cb", submit_result,
                         submit_values, ARRAYSIZE(submit_values));
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (frame_process_is_dwm()) {
    static volatile LONG observed;
    LONG ordinal = InterlockedIncrement(&observed);
    if (ordinal > 0 && ((ordinal & (ordinal - 1)) == 0)) {
      UINT primary[7] = {(UINT)ordinal, written_count,
          request.NumPrimaries,
          request.NumPrimaries ? request.WrittenPrimaries[0] : 0u,
          trackedAllocation, (UINT)submit_result,
          request.RenderCBSequence};
      AdmissionUmdDiagnostic("measure-written-submit", submit_result,
                             primary, ARRAYSIZE(primary));
    }
  }
  device->FrameSubmitStatus = submit_result;
#endif
  if (FAILED(submit_result)) {
    device->GpuvaFailure = submit_result;
    AdmissionUmdScreenCpuAccessSnapshot(device, submit_result, 2u);
    return 0;
  }
  uint64_t internal = device->NextRenderFence + 1;
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  device->FrameSubmittedFence = internal;
#endif
  if(!signal_render(device,internal)) {
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
    device->FrameSubmitStatus = E_FAIL;
#endif
    device->DrawTerminal=TRUE;return 2;
  }
  int finished=finish_submission(device,internal,request.RenderCBSequence,fence);
  if(finished!=1) return finished;
  /* EXP1093: the queued submission's slots stay held (SubmissionHolds) until
   * retirement but may join the next submission; remember the fence an
   * upload into them must wait for. */
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  for(UINT i=0;i<HELD_COUNT(device);++i) {
    auto *slot=HELD_SLOT(device,i);
    if(slot->CopyHeld) {slot->CopyHeld=FALSE;slot->LastUseFence=*fence;}
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  {
    static volatile LONG receipts;
    if (InterlockedIncrement(&receipts) <= 16) {
      UINT values[9] = {(UINT)(ULONG_PTR)device->KernelContext,
          (UINT)((ULONGLONG)(ULONG_PTR)device->KernelContext >> 32),
          (UINT)va, (UINT)(va >> 32), (UINT)internal,
          (UINT)(internal >> 32), (UINT)*fence, (UINT)(*fence >> 32),
          request.RenderCBSequence};
      AdmissionUmdDiagnostic("measure-render-fence", S_OK, values,
                             ARRAYSIZE(values));
    }
  }
#endif
  return 1;
}

static int wait_render(void *context, uint64_t fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  if (device && device->PendingRenderFence &&
      fence >= device->PendingRenderFence && !complete_render(device))
    return 0;
  int waited = wait_object(device, device ? device->RenderSyncObject : 0, fence);
#if defined(APPLE_AGX_EXP907_FRAME_RECEIPT)
  if (waited && device != NULL && device->FrameCompletedFence < fence)
    device->FrameCompletedFence = fence;
#endif
  return waited;
}

#ifdef APPLE_AGX_NATIVE_STAGING
int AdmissionUmdGpuvaWaitNativeStaging(ADMISSION_UMD_DEVICE *device,
                                      unsigned long long fence) {
  if (!device || device->DrawTerminal || (fence && !wait_render(device, fence)))
    return 0;
  MemoryBarrier();
  return 1;
}
#endif

/* EXP1082: non-blocking: whether the GPU has signalled this render fence. */
static int query_render(void *context, uint64_t fence) {
  ADMISSION_UMD_DEVICE *device = (ADMISSION_UMD_DEVICE *)context;
  return device && device->RenderFenceAddress && fence &&
         *device->RenderFenceAddress >= fence;
}

static int private_escape(void *context, APPLE_AGX_G3_PRIVATE_REQUEST *payload) {
  ADMISSION_UMD_DEVICE *device=(ADMISSION_UMD_DEVICE *)context;
  D3DDDICB_ESCAPE request={};
  if(!device || device->Magic!=ADMISSION_UMD_DEVICE_MAGIC || !payload ||
     !device->Adapter || device->Adapter->Magic!=ADMISSION_UMD_ADAPTER_MAGIC ||
     !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
     !device->KernelContext || !device->KernelCallbacks ||
     !device->KernelCallbacks->pfnEscapeCb || device->ScreenClosing) return 0;
  /* Unlike the other device callbacks, EscapeCb takes hRTAdapter. The
   * optional context must be paired with its owning hRTDevice in the request. */
  request.hDevice=device->RuntimeDevice.handle;
  /* The KMD owns scene lifetime. RELEASE may acknowledge a deferred free;
   * its reaper retains queued/submitting/leased storage until owner safety
   * and broker unmap/revoke are proven, without adapter-global GPU idle. */
  request.Flags.HardwareAccess=0u;
  request.hContext=device->KernelContext;
  request.pPrivateDriverData=payload;request.PrivateDriverDataSize=sizeof(*payload);
  UINT operation=payload->Operation,width=payload->Width,height=payload->Height,
      utile=(payload->UtileWidth<<8)|payload->UtileHeight,layers=payload->Layers,
      samples=payload->Samples;
  LARGE_INTEGER scene_start={}, scene_end={};
  (void)QueryPerformanceCounter(&scene_start);
  unsigned wait_pfnEscapeCb_5=AdmissionUmdWaitBegin(AgxWaitSceneEscape);
  HRESULT hr=device->KernelCallbacks->pfnEscapeCb(
      device->Adapter->RuntimeAdapter.handle,&request);
  AdmissionUmdWaitEnd(wait_pfnEscapeCb_5);
  (void)QueryPerformanceCounter(&scene_end);
  /* rc103 receipt-only (EXP2037a: 4 scene escapes took 1.29 s of the scored
   * frame 1->2 and, without a receipt, were charged to the next one,
   * measure-touch): a private scene request of at least 10 ms, as
   * measure-scene-escape {operation, us, width, height, utile w << 8 | h,
   * layers | samples << 8, result}. Cached ACQUIRE/RELEASE pairs (about
   * 50 us) stay silent. */
  if(qpc_at_least_10ms(scene_end.QuadPart-scene_start.QuadPart)) {
    UINT values[7]={operation,qpc_us(scene_end.QuadPart-scene_start.QuadPart),
        width,height,utile,layers|(samples<<8),(UINT)hr};
    AdmissionUmdDiagnostic("measure-scene-escape",hr,values,ARRAYSIZE(values));
  }
  if(FAILED(hr)) {
    /* EXP873 diagnostic: which private scene request the KMD refused. */
    UINT values[7]={operation,(UINT)hr,width,height,utile,layers,samples};
    AdmissionUmdDiagnostic("reject-private-escape",hr,values,ARRAYSIZE(values));
  }
  return SUCCEEDED(hr);
}

/* RC35: collect already-completed records only. The adapter ring is always
 * cheap to fill; escapes and text formatting run only when capture is enabled.
 * Four bounded pages avoid turning diagnostics into an unbounded work loop. */
VOID AdmissionUmdGpuCompletionDrain(ADMISSION_UMD_DEVICE *device,
    unsigned long long *cursor) {
  unsigned page;
  if (!AdmissionUmdMeasureEnabled() || !device || !cursor ||
      device->Magic != ADMISSION_UMD_DEVICE_MAGIC || !device->Adapter ||
      device->Adapter->Magic != ADMISSION_UMD_ADAPTER_MAGIC ||
      !device->KernelCallbacks || !device->KernelCallbacks->pfnEscapeCb ||
      !device->RuntimeDevice.handle || !device->KernelContext || device->ScreenClosing)
    return;
  for (page = 0; page < 4u; ++page) {
    ADMISSION_GPU_COMPLETION_QUERY query = {0};
    D3DDDICB_ESCAPE request = {0};
    HRESULT hr;
    unsigned i;
    query.Magic = ADMISSION_GPU_TIMESTAMP_QUERY_MAGIC;
    query.Version = ADMISSION_GPU_COMPLETION_VERSION;
    query.Bytes = sizeof(query);
    query.Cursor = *cursor;
    request.hDevice = device->RuntimeDevice.handle;
    request.hContext = device->KernelContext;
    request.pPrivateDriverData = &query;
    request.PrivateDriverDataSize = sizeof(query);
    unsigned wait_pfnEscapeCb_6=AdmissionUmdWaitBegin(AgxWaitCompletionEscape);
    hr = device->KernelCallbacks->pfnEscapeCb(device->Adapter->RuntimeAdapter.handle, &request);
    AdmissionUmdWaitEnd(wait_pfnEscapeCb_6);
    if (FAILED(hr) || query.Count > ADMISSION_GPU_COMPLETION_PAGE || !query.Frequency) {
      AdmissionUmdDiagnostic("measure-gpu-collection-error", FAILED(hr) ? hr : E_FAIL, NULL, 0);
      return;
    }
    for (i = 0; i < query.Count; ++i) {
      const ADMISSION_GPU_COMPLETION *r = &query.Record[i];
      const UINT completion[] = {(UINT)r->Sequence, (UINT)(r->Sequence >> 32),
          (UINT)r->CommandVa, (UINT)(r->CommandVa >> 32), r->Fence, r->Kind, r->Status,
          (UINT)r->SubmitQpc, (UINT)(r->SubmitQpc >> 32),
          (UINT)r->CompleteQpc, (UINT)(r->CompleteQpc >> 32),
          (UINT)query.Frequency, (UINT)(query.Frequency >> 32)};
      const UINT stages[] = {(UINT)r->Sequence, (UINT)(r->Sequence >> 32),
          (UINT)r->Start, (UINT)(r->Start >> 32), (UINT)r->End, (UINT)(r->End >> 32),
          (UINT)r->TaStart, (UINT)(r->TaStart >> 32), (UINT)r->TaEnd, (UINT)(r->TaEnd >> 32)};
      AdmissionUmdDiagnostic("measure-gpu-completion", S_OK, completion, ARRAYSIZE(completion));
      AdmissionUmdDiagnostic("measure-gpu-stages", S_OK, stages, ARRAYSIZE(stages));
      /* rc79: only renders with a timed compute prelude add a row. */
      if (r->PreludeEnd) {
        const UINT prelude[] = {(UINT)r->Sequence, (UINT)(r->Sequence >> 32),
            (UINT)r->PreludeStart, (UINT)(r->PreludeStart >> 32),
            (UINT)r->PreludeEnd, (UINT)(r->PreludeEnd >> 32)};
        AdmissionUmdDiagnostic("measure-gpu-prelude", S_OK, prelude, ARRAYSIZE(prelude));
      }
      /* rc79: cumulative TVB overflows (partial renders) of the manager. */
      if (r->Kind == ADMISSION_GPU_TIMESTAMP_RENDER && !r->Status) {
        const UINT tvb[] = {(UINT)r->Sequence, (UINT)(r->Sequence >> 32),
            r->TvbOverflows, r->TvbMaxPages};
        AdmissionUmdDiagnostic("measure-gpu-tvb", S_OK, tvb, ARRAYSIZE(tvb));
      }
    }
    {
      const UINT coverage[] = {(UINT)query.Cursor, (UINT)(query.Cursor >> 32),
          (UINT)query.Newest, (UINT)(query.Newest >> 32),
          (UINT)query.Lost, (UINT)(query.Lost >> 32), query.Reset,
          (UINT)query.MissingTiming, (UINT)(query.MissingTiming >> 32),
          (UINT)*cursor, (UINT)(*cursor >> 32)};
      AdmissionUmdDiagnostic("measure-gpu-coverage", S_OK, coverage, ARRAYSIZE(coverage));
    }
    *cursor = query.Cursor;
    if (query.Cursor == query.Newest) break;
  }
}

/* GPU timestamps: the KMD's firmware start/end of this process's completed
 * batch (ADMISSION_GPU_TIMESTAMP_QUERY, docs/superpowers/plans/
 * 2026-10-16-gpu-timestamps.md). */
static int gpu_timestamps(void *context, uint64_t command_va, uint64_t *start,
                          uint64_t *end, uint64_t *frequency, uint64_t *qpc) {
  ADMISSION_UMD_DEVICE *device=(ADMISSION_UMD_DEVICE *)context;
  ADMISSION_GPU_TIMESTAMP_QUERY query={};
  D3DDDICB_ESCAPE request={};
  if(!device || device->Magic!=ADMISSION_UMD_DEVICE_MAGIC ||
     !start || !end || !frequency || !qpc ||
     !device->Adapter || device->Adapter->Magic!=ADMISSION_UMD_ADAPTER_MAGIC ||
     !device->Adapter->RuntimeAdapter.handle || !device->RuntimeDevice.handle ||
     !device->KernelContext || !device->KernelCallbacks ||
     !device->KernelCallbacks->pfnEscapeCb || device->ScreenClosing) return 0;
  query.Magic=ADMISSION_GPU_TIMESTAMP_QUERY_MAGIC;
  query.Version=ADMISSION_GPU_TIMESTAMP_QUERY_VERSION;
  query.Bytes=sizeof(query);
  query.CommandVa=command_va;
  request.hDevice=device->RuntimeDevice.handle;
  request.hContext=device->KernelContext;
  request.Flags.HardwareAccess=0u;
  request.pPrivateDriverData=&query;request.PrivateDriverDataSize=sizeof(query);
  unsigned wait_pfnEscapeCb_7=AdmissionUmdWaitBegin(AgxWaitTimestampEscape);
  HRESULT hr=device->KernelCallbacks->pfnEscapeCb(
      device->Adapter->RuntimeAdapter.handle,&request);
  AdmissionUmdWaitEnd(wait_pfnEscapeCb_7);
  {
    /* EXP1341 receipt-only: each answer and the KMD's newest compute
     * capture (first 64 per process; measure- lines are outside the
     * normal 128-record trace budget, which startup lines consume). */
    static volatile LONG traced;
    if(InterlockedIncrement(&traced)<=64) {
      UINT values[14]={(UINT)command_va,(UINT)(command_va>>32),query.Found,query.Kind,
          (UINT)query.Start,(UINT)query.End,query.ComputeFence,query.ComputeRequested,
          (UINT)query.ComputeCommandVa,(UINT)(query.ComputeCommandVa>>32),
          (UINT)query.ComputeWords[0],(UINT)query.ComputeWords[1],
          (UINT)query.ComputeWords[2],(UINT)query.ComputeWords[3]};
      AdmissionUmdDiagnostic("measure-gpu-timestamps",hr,values,ARRAYSIZE(values));
    }
  }
  if(FAILED(hr) || !query.Found || !query.End || !query.Frequency) return 0;
  *start=query.Start;*end=query.End;*frequency=query.Frequency;*qpc=query.Qpc;
  return 1;
}

#ifdef __cplusplus
extern "C"
#endif
const AGX_WIN32_GPUVA_OPS *AdmissionUmdGpuvaOperations(void) {
  static const AGX_WIN32_GPUVA_OPS operations = {
      reserve_va, map_va, free_va, make_resident, wait_paging,
      submit, wait_render, evict, private_escape, query_render,
      gpu_timestamps, map_va_at};
  return &operations;
}
#endif
