"""DEFER-MAP (APPLE_AGX_DEFER_MAP_WAIT): a new buffer's map returns before its
paging fence; every use of the buffer waits for that fence first.

WHAT REAL BUG WILL THIS CATCH? A GPU submission, copy escape, trim, VA free,
CPU map or deallocation that reaches Windows while the page tables of a new
buffer are still being written; a failed fence that is forgotten once the
creation has returned; a buffer another device can see being deferred.
Level 2 (=2) also queues the map behind a pending MakeResident: that fence
must survive a map that is refused or returns none, a slot already marked
Resident must not pass as finished, and a terminal device must be torn down
without a wait and without freeing anything still pending.
The replay runs the driver's own functions against a paging queue model."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

import umd_slot_mock  # umd_slot_array.h is on the include path

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd/src'
GPUVA = (UMD / 'umd_gpuva_windows.c').read_text()
SCREEN = (UMD / 'umd_win32_screen.c').read_text()
RUNTIME = (UMD / 'umd_runtime_device.c').read_text()


def functions(text):
    """name -> source of every function defined at column 0"""
    found = {}
    for m in re.finditer(r'(?m)^(?:static |extern )?[A-Za-z_][\w \*]*?\b(\w+)\([^;{}]*\)\s*\{', text):
        start = text.index('{', m.end() - 1); depth = 1; end = start + 1
        while depth and end < len(text):  # an #if branch may leave one open
            depth += (text[end] == '{') - (text[end] == '}'); end += 1
        if not depth:
            found[m.group(1)] = text[m.start():end]
    return found


BODY = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "umd_va_alias.h"
typedef int HRESULT, BOOL; typedef unsigned UINT, ULONG, D3DKMT_HANDLE; typedef int LONG; typedef size_t SIZE_T; typedef void VOID;
typedef unsigned long long APPLE_AGX_U64;
typedef unsigned long long ULONGLONG, UINT64; typedef long long LONGLONG, LONG64;
typedef uintptr_t ULONG_PTR; typedef void *HANDLE;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_PENDING ((HRESULT)0x8000000Au)
#define E_FAIL ((HRESULT)0x80004005u)
#define E_INVALIDARG ((HRESULT)0x80070057u)
#define E_OUTOFMEMORY ((HRESULT)0x8007000Eu)
#define ERROR_BUSY 170
#define HRESULT_FROM_WIN32(e) ((HRESULT)(0x80070000u|(e)))
#define HEAP_ZERO_MEMORY 8u
#define MEM_RELEASE 0x8000u
#define ZeroMemory(p,n) memset((void*)(p),0,(n))
#define APPLE_AGX_GPUVA_WINSYS 1
#define ADMISSION_UMD_IN_FLIGHT_SETS 4u
#define ADMISSION_UMD_VA_ALIAS_INITIAL 4u
#define ADMISSION_UMD_SOURCE_HOLD_LIMIT 2u
#define ADMISSION_UMD_SCREEN_FENCE_LIMIT 2u
#define ADMISSION_UMD_ADAPTER_MAGIC 0x66u
#define SUCCEEDED(h) ((h)>=0)
#define FAILED(h) ((h)<0)
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) 4u
#define ADMISSION_UMD_DEVICE_MAGIC 0x55u
#define AGX_GPUVA_MAP_WRITE 1u
#define AGX_GPUVA_MAP_EXECUTE 2u
#define D3DDDI_ALLOCATIONPRIORITY_NORMAL 0x78000000u
#define APPLE_AGX_G4_TOUCH_MAGIC 1u
enum { AppleAgxWin32BufferShareable = 0x40u };
enum { ADMISSION_UMD_SETTLE_SUBMIT = 1, ADMISSION_UMD_SETTLE_TOUCH, ADMISSION_UMD_SETTLE_COPY,
  ADMISSION_UMD_SETTLE_CPU_MAP, ADMISSION_UMD_SETTLE_TRIM, ADMISSION_UMD_SETTLE_FREE_VA,
  ADMISSION_UMD_SETTLE_DESTROY, ADMISSION_UMD_SETTLE_RESTORE };
static LONG64 InterlockedCompareExchange64(volatile LONG64 *p, LONG64 n, LONG64 o) { __atomic_compare_exchange_n(p, &o, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return o; }
static LONG64 InterlockedAdd64(volatile LONG64 *p, LONG64 v) { return __atomic_add_fetch(p, v, __ATOMIC_SEQ_CST); }
static LONG InterlockedIncrement(volatile LONG *p) { return __atomic_add_fetch(p, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedExchange(volatile LONG *p, LONG v) { return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST); }
static LONG64 ReadAcquire64(const volatile LONG64 *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
union LARGE_INTEGER { LONGLONG QuadPart; };
static std::atomic<LONGLONG> qpc_now;
static int QueryPerformanceCounter(LARGE_INTEGER *t) { t->QuadPart = qpc_now += 24000; return 1; }
static int QueryPerformanceFrequency(LARGE_INTEGER *f) { f->QuadPart = 24000000; return 1; }
typedef int SRWLOCK;
static void AcquireSRWLockExclusive(SRWLOCK *) {} static void ReleaseSRWLockExclusive(SRWLOCK *) {}
static void AcquireSRWLockShared(SRWLOCK *) {} static void ReleaseSRWLockShared(SRWLOCK *) {}
static const char *no_trim;
static unsigned GetEnvironmentVariableA(const char *n, char *o, unsigned z) { if (!no_trim || strcmp(n, "APPLE_AGX_D3D12_DISABLE_TRIM") || z < 2) return 0; strcpy(o, no_trim); return 1; }
static void *GetProcessHeap() { return nullptr; }
static void *HeapAlloc(void *, unsigned, size_t n) { return calloc(1, n); }
static void *HeapReAlloc(void *, unsigned, void *p, size_t n) { return realloc(p, n); }
static void HeapFree(void *, unsigned, void *p) { free(p); }
static int VirtualFree(void *, size_t, unsigned) { return 1; }
#include "umd_cpu_access.h"
#include "umd_residency_trim.h"
#include "agx_win32_submission_window.h"
struct D3DDDI_MAKERESIDENT { struct { UINT CantTrimFurther; } Flags; D3DKMT_HANDLE hPagingQueue; UINT NumAllocations; const D3DKMT_HANDLE *AllocationList; const UINT *PriorityList; ULONGLONG PagingFenceValue, NumBytesToTrim; };
struct D3DDDICB_EVICT { struct { UINT EvictOnlyIfNecessary; } Flags; UINT NumAllocations; const D3DKMT_HANDLE *AllocationList; ULONGLONG NumBytesToTrim; };
struct D3DDDICB_DEALLOCATE { HANDLE hResource; UINT NumAllocations; const D3DKMT_HANDLE *HandleList; };
struct D3DDDICB_ESCAPE { HANDLE hDevice; };
struct D3DDDI_DESTROYPAGINGQUEUE { D3DKMT_HANDLE hPagingQueue; };
struct D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT { D3DKMT_HANDLE hSyncObject; };
struct D3DDDICB_DESTROYCONTEXT { HANDLE hContext; };
struct APPLE_AGX_G3_COPY_REQUEST { int unused; };
struct ADMISSION_UMD_RETIREMENT { D3DKMT_HANDLE KernelAllocation; };
struct ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT { ULONG Undeallocated; HRESULT FirstError, LastError; };
struct ADAPTER { UINT Magic; struct { void *handle; } RuntimeAdapter; };
struct PROT { UINT Write:1; UINT Execute:1; };
struct D3DDDI_MAPGPUVIRTUALADDRESS { D3DKMT_HANDLE hPagingQueue; ULONGLONG BaseAddress; D3DKMT_HANDLE hAllocation; ULONGLONG OffsetInPages, SizeInPages; PROT Protection; ULONGLONG VirtualAddress, PagingFenceValue; };
struct D3DDDICB_FREEGPUVIRTUALADDRESS { ULONGLONG BaseAddress, Size; };
struct D3DDDICB_SUBMITCOMMAND { ULONGLONG Commands; UINT CommandLength, BroadcastContextCount; HANDLE BroadcastContext[1]; void *pPrivateDriverData; UINT PrivateDriverDataSize, RenderCBSequence; };
struct APPLE_AGX_G4_TOUCH { unsigned Magic, Bytes; };
struct ADMISSION_UMD_SCREEN_BUFFER { BOOL UploadMissed; uint64_t Token; BOOL Active, Transition, Resident, Borrowed, Direct, SystemDirect, Mapped, CopyHeld, KmtResidencyHeld, HeapStaging; UINT Flags, SourceHolds, SubmissionHolds;
  D3DKMT_HANDLE KernelAllocation, StagingAllocation; uint64_t CanonicalGpuVa, TrimRecency, LastUseFence, Bytes; void *NativeBo, *NativeBackend, *NativeMapRelease; unsigned char *PrivateStaging, *HeapStagingShadow; ADMISSION_UMD_CPU_ACCESS CpuAccess; };
struct CB { HRESULT (*pfnMakeResidentCb)(void *, D3DDDI_MAKERESIDENT *); HRESULT (*pfnMapGpuVirtualAddressCb)(void *, D3DDDI_MAPGPUVIRTUALADDRESS *);
  HRESULT (*pfnFreeGpuVirtualAddressCb)(void *, D3DDDICB_FREEGPUVIRTUALADDRESS *); HRESULT (*pfnSubmitCommandCb)(void *, D3DDDICB_SUBMITCOMMAND *); void *pfnSignalSynchronizationObjectFromGpu2Cb;
  HRESULT (*pfnEvictCb)(void *, D3DDDICB_EVICT *); HRESULT (*pfnDeallocateCb)(void *, D3DDDICB_DEALLOCATE *); HRESULT (*pfnDestroyPagingQueueCb)(void *, D3DDDI_DESTROYPAGINGQUEUE *);
  HRESULT (*pfnDestroySynchronizationObjectCb)(void *, D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *); HRESULT (*pfnDestroyContextCb)(void *, D3DDDICB_DESTROYCONTEXT *); void *pfnEscapeCb; };
struct ADMISSION_UMD_SCREEN_FENCE { BOOL Active; UINT Token; };
#define AdmissionUmdGpuvaLastUpload(d, s) ((void)0)
#include "umd_slot_array.h"
struct ADMISSION_UMD_DEVICE { UINT CopyBusyLost, UploadsPending; UINT Magic; uint64_t NextRenderFence; ADMISSION_UMD_SLOT_ARRAY<ADMISSION_UMD_SCREEN_BUFFER,4> ScreenBuffers; SRWLOCK ScreenBufferLock; CB *KernelCallbacks;
  struct { void *handle; } RuntimeDevice; D3DKMT_HANDLE PagingQueue, PagingSyncObject, RenderSyncObject; volatile UINT64 *PagingFenceAddress, *RenderFenceAddress; HANDLE KernelContext;
  volatile LONG RenderCbSequence; BOOL DrawTerminal, ScreenClosing; HRESULT GpuvaFailure; uint64_t PagingWaitToken, PagingDeferToken;
  UINT PagingDefer; volatile LONG ResidencyDeferOpen, ResidencyDeferTotal; volatile LONG64 PagingDeferPending, PagingDeferDone; volatile LONG PagingDeferOpen, PagingDeferTotal, PagingDeferWaits; volatile LONG64 PagingDeferWaitMicros;
  ADMISSION_UMD_VA_ALIAS *VaAliases; UINT VaAliasCount, VaAliasCapacity, SubmissionWindow; BOOL BorrowedContext; ADAPTER *Adapter; HRESULT LastScreenError;
  void *DrawSubmission, *NativeBatchTransaction, *QuiescedKernelContext, *CommandBuffer, *AllocationList, *PatchList; UINT NativeBackendCount, CommandBufferSize, AllocationListSize, PatchListSize; BOOL KernelContextQuiesced, RetirementTerminal;
  struct { BOOL Active; } SourceHolds[2], Screen; ADMISSION_UMD_SCREEN_FENCE ScreenFences[2]; UINT Win32Generation, RetirementErrorCount, RetirementUndeallocated; HRESULT LastRetirementError; int Retirement, PrimaryRetention; };

/* One paging queue: operations complete in order, at a CPU wait or on
 * advance(). A use of a VA whose map is incomplete is the bug. */
static std::string order; static volatile UINT64 completed, queued; static bool fail_wait, refuse_map, map_done; static unsigned refuse_residency;
static std::atomic<unsigned> early;
static HRESULT make(void *, D3DDDI_MAKERESIDENT *r) { order += "R"; if (refuse_residency) { --refuse_residency; r->NumBytesToTrim = 1; return E_OUTOFMEMORY; } r->PagingFenceValue = ++queued; return E_PENDING; }
static HRESULT map(void *, D3DDDI_MAPGPUVIRTUALADDRESS *m) { order += "M"; if (map_done) { m->VirtualAddress = m->BaseAddress; m->PagingFenceValue = 0; return S_OK; } m->VirtualAddress = m->BaseAddress; m->PagingFenceValue = ++queued; return refuse_map ? E_FAIL : E_PENDING; }
static void use() { if (completed < queued) ++early; }
static HRESULT unmap(void *, D3DDDICB_FREEGPUVIRTUALADDRESS *) { order += "F"; use(); return S_OK; }
static HRESULT kick(void *, D3DDDICB_SUBMITCOMMAND *) { order += "S"; use(); return S_OK; }
static HRESULT page_out(void *, D3DDDICB_EVICT *) { order += "E"; use(); return S_OK; }
static HRESULT dealloc(void *, D3DDDICB_DEALLOCATE *) { order += "D"; use(); return S_OK; }
static HRESULT end_queue(void *, D3DDDI_DESTROYPAGINGQUEUE *) { order += "Q"; use(); return S_OK; }
static HRESULT end_sync(void *, D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *) { return S_OK; }
static HRESULT end_context(void *, D3DDDICB_DESTROYCONTEXT *) { return S_OK; }
static int wait_object(ADMISSION_UMD_DEVICE *d, D3DKMT_HANDLE object, uint64_t fence) {
  if (object != d->PagingSyncObject) return 1;
  order += "W"; if (fail_wait) return 0;
  if (completed < fence) completed = fence; return 1; }
static int signal_render(ADMISSION_UMD_DEVICE *, uint64_t) { return 1; }
static void va_record(const void *, UINT, ULONGLONG, D3DKMT_HANDLE, ULONGLONG, ULONGLONG, HRESULT) {}
static std::vector<UINT> receipt; static unsigned rejects;
static void AdmissionUmdDiagnostic(const char *name, HRESULT, const UINT *v, UINT n) {
  if (std::string(name) == "measure-paging-defer") receipt.assign(v, v + n);
  if (std::string(name) == "reject-paging-defer") ++rejects; }
static ULONGLONG AdmissionUmdWatchVa() { return 0; }
static void watch_slots(ADMISSION_UMD_DEVICE *, UINT, const uint64_t *, unsigned, const D3DKMT_HANDLE *, unsigned, ULONGLONG, HRESULT) {}
static void AdmissionUmdVaRecordDeallocate(const void *, ULONGLONG, D3DKMT_HANDLE, ULONGLONG, HRESULT) {}
static void AdmissionUmdScreenCpuAccessReceipt(ADMISSION_UMD_DEVICE *, ADMISSION_UMD_SCREEN_BUFFER *, HRESULT, UINT) {}
static int AdmissionUmdScreenUnmapBuffer(void *, APPLE_AGX_U64) { return 0; }
static int AdmissionUmdScreenRetireFence(void *, UINT) { return 1; }
static int AgxWin32ScreenInvalidate(void *, UINT) { return 1; }
static void *AdmissionUmdRetentionDeviceDestroy(int *) { return nullptr; }
static HRESULT AdmissionUmdRetirementDeallocate(int *, ADMISSION_UMD_RETIREMENT *) { return S_OK; }
static void AdmissionUmdRetentionReceipt(ADMISSION_UMD_DEVICE *, UINT, UINT, HRESULT) {}
static void AdmissionUmdRetirementQueue(int *, ADMISSION_UMD_RETIREMENT *) {}
static void AdmissionUmdRetirementFree(ADMISSION_UMD_RETIREMENT *) {}
static void AdmissionUmdRetirementFinalize(int *, ADMISSION_UMD_RETIREMENT_FINALIZE_RESULT *r) { *r = {}; }
static void AdmissionUmdSetError(ADMISSION_UMD_DEVICE *, HRESULT) {}
static bool defer_residency(ADMISSION_UMD_DEVICE *, uint64_t, uint64_t);
static int wait_paging_at(ADMISSION_UMD_DEVICE *, uint64_t, UINT, uint64_t);
int AdmissionUmdGpuvaSettlePaging(ADMISSION_UMD_DEVICE *, UINT);
@@FUNCS@@
static ADAPTER adapter = {ADMISSION_UMD_ADAPTER_MAGIC, {(void *)1}};
static CB cb = {make, map, unmap, kick, (void *)1, page_out, dealloc, end_queue, end_sync, end_context, (void *)1};
static void reset(ADMISSION_UMD_DEVICE *d, UINT on) {
  free(d->VaAliases); *d = {}; d->Adapter = &adapter; d->RuntimeDevice.handle = (void *)1; d->BorrowedContext = TRUE; d->SubmissionWindow = 1; refuse_map = map_done = false; refuse_residency = 0; no_trim = nullptr; d->Magic = ADMISSION_UMD_DEVICE_MAGIC; d->KernelCallbacks = &cb; d->PagingQueue = 3; d->PagingSyncObject = 9; d->RenderSyncObject = 8;
  d->KernelContext = (void *)1; d->PagingDefer = on; d->PagingFenceAddress = &completed;
  for (UINT i = 0; i < 4; ++i) { d->ScreenBuffers[i] = {}; d->ScreenBuffers[i].Token = 7 + i; d->ScreenBuffers[i].Active = 1; d->ScreenBuffers[i].KernelAllocation = 0x40 + i; d->ScreenBuffers[i].Bytes = 65536; d->ScreenBuffers[i].SystemDirect = TRUE; }
  completed = queued = 0; early = 0; fail_wait = false; rejects = 0; receipt.clear(); order.clear(); }
/* the winsys bind: map, then wait_paging when the map returned a fence */
static int bind(ADMISSION_UMD_DEVICE *d, uint64_t token) {
  uint64_t fence = 0; const int mapped = map_va(d, token, token << 20, 16, AGX_GPUVA_MAP_WRITE, &fence);
  return (mapped == 1 || mapped == 2) && (!fence || wait_paging(d, fence)); }
static void level_one() {
  ADMISSION_UMD_DEVICE d = {};
  /* off: exactly the old order, nothing recorded */
  reset(&d, FALSE); assert(bind(&d, 7) && order == "RWMW" && completed == 2);
  assert(AdmissionUmdGpuvaSettlePaging(&d, ADMISSION_UMD_SETTLE_SUBMIT) && order == "RWMW");
  assert(!d.PagingDeferPending && !d.PagingDeferDone && !d.PagingDeferTotal && receipt.empty());
  /* on: residency is still waited before the map, the map is not; the next
   * creation's residency wait covers it (one queue, in order) */
  reset(&d, TRUE); assert(bind(&d, 7) && order == "RWM" && completed == 1 && d.PagingDeferOpen == 1);
  assert(bind(&d, 8) && order == "RWMRWM" && completed == 3 && d.PagingDeferOpen == 1);
  assert(receipt.size() == 10 && receipt[7] == 1 && !receipt[8] && !receipt[9] && receipt[0] == 2 && receipt[1] == 1 && receipt[2] > 0);
  /* a submission waits once, for the newest map, before it reaches Windows */
  order.clear(); assert(touch_device(&d, 8ull << 20) && order == "WS" && !early);
  assert(receipt[0] == 16u + ADMISSION_UMD_SETTLE_TOUCH && receipt[1] == 1 && receipt[4] == 2 && receipt[5] == 2);
  order.clear(); assert(touch_device(&d, 8ull << 20) && order == "S");
  /* already complete: no wait, still counted as closed */
  assert(bind(&d, 9)); completed = queued; order.clear();
  assert(touch_device(&d, 1) && order == "S" && !early && receipt[1] == 1 && receipt[2] == 0 && !d.PagingDeferOpen);
  /* a VA free under a pending map waits first */
  assert(bind(&d, 10)); order.clear(); assert(free_va(&d, 10ull << 20, 65536) && order == "WF" && !early);
  /* failed fence: first use refuses, nothing reaches Windows, no retry passes */
  reset(&d, TRUE); assert(bind(&d, 7)); fail_wait = true; order.clear();
  assert(!touch_device(&d, 1) && order == "W" && d.DrawTerminal && d.GpuvaFailure == E_FAIL && rejects == 1);
  fail_wait = false; order.clear();
  assert(!free_va(&d, 7ull << 20, 65536) && !AdmissionUmdGpuvaSettlePaging(&d, ADMISSION_UMD_SETTLE_SUBMIT) && order.empty());
  assert(!bind(&d, 8));
  /* buffers another device or a present can use keep the wait at creation */
  for (unsigned kind = 0; kind < 3; ++kind) {
    reset(&d, TRUE); auto &s = d.ScreenBuffers[0]; s.Borrowed = kind == 0; s.Direct = kind == 1; s.Flags = kind == 2 ? AppleAgxWin32BufferShareable : 0u;
    assert(bind(&d, 7) && order == "RWMW" && completed == 2 && !d.PagingDeferTotal); }
  /* a submission's own MakeResident fence is never deferred */
  reset(&d, TRUE); assert(bind(&d, 7)); order.clear(); ++queued; assert(wait_paging(&d, queued) && order == "W" && completed == queued);
  /* a refused map must not turn the next submission's fence into a deferral */
  reset(&d, TRUE); refuse_map = true; assert(!bind(&d, 7)); refuse_map = false; order.clear();
  assert(wait_paging(&d, queued) && order == "W" && !d.PagingDeferTotal);
  /* a buffer created on one thread, used on another as soon as it exists */
  reset(&d, TRUE); std::atomic<int> ready{0}, used{0};
  std::thread user([&] { for (int i = 1; i <= 2000; ++i) { while (ready < i) std::this_thread::yield(); assert(touch_device(&d, 1)); used = i; } });
  for (int i = 1; i <= 2000; ++i) { d.ScreenBuffers[0].Resident = 0; assert(bind(&d, 7)); ready = i; while (used < i) std::this_thread::yield(); }
  user.join(); assert(!early && d.PagingDeferTotal == 2000 && !d.PagingDeferOpen);
}
/* every way a deferred fence can be asked for; 1 = the use went ahead */
static int use_buffer(ADMISSION_UMD_DEVICE *d, unsigned kind) {
  uint64_t token = 7, fence = 0; UINT n = 0; APPLE_AGX_G3_COPY_REQUEST copy = {};
  switch (kind) {
  case 0: return make_resident(d, &token, 1, &fence) == 1 && !fence && submit(d, nullptr, 0, 7ull << 20, 4, nullptr, 0, &fence) == 1; /* the Resident fast path */
  case 1: return touch_device(d, 7ull << 20);
  case 2: return copy_escape(d, &copy);
  case 3: { d->ScreenBuffers[0].Transition = TRUE; int ok = AdmissionUmdGpuvaRestoreCpuMapResidency(d, 7); d->ScreenBuffers[0].Transition = FALSE; if (ok) { order += "L"; use(); } return ok; }
  case 4: { int ok = restore_residency(d, 7); if (ok) { order += "L"; use(); } return ok; }
  case 5: return trim_residency(d, 1, &n) != 0;
  case 6: return free_va(d, 7ull << 20, 65536);
  default: return AdmissionUmdScreenDestroyBuffer(d, 7);
  } }
static const char *const used[8] = {"S", "S", "E", "L", "L", "E", "F", "D"};
static void level_two() {
  ADMISSION_UMD_DEVICE d = {};
  /* nothing is waited in the creation; the map is behind MakeResident */
  reset(&d, 2); assert(bind(&d, 7) && order == "RM" && !completed && queued == 2);
  assert(d.ResidencyDeferOpen == 1 && d.PagingDeferOpen == 1 && d.ScreenBuffers[0].Resident);
  assert(bind(&d, 8) && order == "RMRM" && !completed);
  order.clear(); assert(touch_device(&d, 1) && order == "WS" && !early && completed == 4);
  assert(receipt.size() == 10 && receipt[1] == 2 && receipt[4] == 2 && receipt[5] == 1 && receipt[7] == 2 && receipt[8] == 2 && receipt[9] == 2);
  /* both fences, or only the residency fence (the map returned none, or was
   * refused): each use waits once and only then goes ahead */
  for (unsigned map_kind = 0; map_kind < 3; ++map_kind)
    for (unsigned kind = 0; kind < 8; ++kind) {
      reset(&d, 2); map_done = map_kind == 1; refuse_map = map_kind == 2;
      assert(bind(&d, 7) == (map_kind != 2) && order == "RM" && !completed);
      if (map_kind) assert(queued == 1u + (map_kind == 2) && d.ResidencyDeferOpen == 1 && !d.PagingDeferOpen);
      if (map_kind == 2) { queued = 1; d.ScreenBuffers[0].CanonicalGpuVa = 7ull << 20; }
      order.clear(); assert(use_buffer(&d, kind)); assert(order == std::string("W") + used[kind] && !early && completed == queued);
      /* the same with a fence that fails: nothing reaches Windows, ever */
      reset(&d, 2); map_done = map_kind == 1; refuse_map = map_kind == 2; (void)bind(&d, 7); d.ScreenBuffers[0].CanonicalGpuVa = 7ull << 20;
      fail_wait = true; order.clear(); assert(!use_buffer(&d, kind) && order == "W" && d.DrawTerminal && rejects == 1);
      fail_wait = false; order.clear();
      for (unsigned again = 0; again < 8; ++again) assert(!use_buffer(&d, again));
      assert(order.empty()); }
  /* a map refused by Windows: the winsys frees the VA, then the buffer goes */
  reset(&d, 2); refuse_map = true; assert(!bind(&d, 7)); queued = 1; order.clear();
  assert(free_va(&d, 7ull << 20, 65536) && AdmissionUmdScreenDestroyBuffer(&d, 7) && order == "WFD" && !early);
  /* an alias of a buffer whose own residency is pending still waits itself */
  reset(&d, 2); assert(bind(&d, 7)); order.clear(); uint64_t fence = 0;
  assert(map_va_at(&d, 7, 0x900000, 0, 16, 0, &fence) == 2 && wait_paging(&d, fence) && order == "MW" && completed == 3 && !d.PagingDeferOpen && !d.ResidencyDeferOpen);
  /* an alias made resident here is not deferred at all */
  reset(&d, 2); assert(map_va_at(&d, 7, 0x900000, 0, 16, 0, &fence) == 2 && order == "RWM");
  /* not eligible, or a pending MakeResident without a fence: as before */
  for (unsigned kind = 0; kind < 3; ++kind) {
    reset(&d, 2); auto &s = d.ScreenBuffers[0]; s.Borrowed = kind == 0; s.Direct = kind == 1; s.Flags = kind == 2 ? AppleAgxWin32BufferShareable : 0u;
    assert(bind(&d, 7) && order == "RWMW" && !d.ResidencyDeferTotal && !d.PagingDeferTotal); }
}
/* MakeResident refused for budget: the calls, results and slots are those of
 * the waiting driver; only waits move. */
static void budget() {
  for (unsigned refusals = 1; refusals < 8; ++refusals) for (unsigned trim = 0; trim < 2; ++trim) {
    std::string calls[3]; int result[3]; BOOL resident[3][4];
    for (UINT level = 0; level < 3; ++level) {
      ADMISSION_UMD_DEVICE d = {}; reset(&d, level); assert(bind(&d, 7) && bind(&d, 8)); order.clear();
      no_trim = trim ? nullptr : "1"; refuse_residency = refusals;
      result[level] = bind(&d, 9);
      for (char c : order) if (c != 'W') calls[level] += c;
      for (UINT i = 0; i < 4; ++i) resident[level][i] = d.ScreenBuffers[i].Resident;
      assert(!early && !d.DrawTerminal); refuse_residency = 0;
      if (d.ScreenBuffers[2].Resident) { order.clear(); assert(touch_device(&d, 1) && !early); }
    }
    for (UINT level = 1; level < 3; ++level) { assert(calls[level] == calls[0] && result[level] == result[0]);
      for (UINT i = 0; i < 4; ++i) assert(resident[level][i] == resident[0][i]); } } }
/* the real final teardown */
static void teardown() {
  for (UINT level = 0; level < 3; ++level) {
    ADMISSION_UMD_DEVICE d = {}; BOOL consumed = FALSE;
    /* healthy: one wait, then the frees, the queue last */
    reset(&d, level); assert(bind(&d, 7) && bind(&d, 8)); order.clear();
    assert(AdmissionUmdRuntimeDeviceFinalize(&d, &consumed) == S_OK && consumed && !early);
    assert(order == (level ? "WDDDDQ" : "DDDDQ"));
    /* already terminal, a fence pending: no wait (so no hang), no eviction,
     * no free, the queue kept; the caller sees a failure */
    reset(&d, level); assert(bind(&d, 7)); const uint64_t pending = queued - completed; assert(level ? pending != 0 : pending == 0);
    d.DrawTerminal = TRUE; order.clear();
    assert(!AdmissionUmdScreenDestroyBuffer(&d, 7) && !AdmissionUmdScreenDestroyBuffer(&d, 7) && order.empty());
    if (level) assert(!free_va(&d, 7ull << 20, 65536) && order.empty());
    assert(AdmissionUmdRuntimeDeviceFinalize(&d, &consumed) != S_OK && !consumed && order.empty() && d.PagingQueue && d.ScreenBuffers[0].KernelAllocation);
    if (!level) continue;
    /* the fence fails during the teardown itself: one wait for the whole
     * device, then the same terminal result */
    reset(&d, level); assert(bind(&d, 7) && bind(&d, 8)); fail_wait = true; order.clear();
    assert(AdmissionUmdRuntimeDeviceFinalize(&d, &consumed) != S_OK && !consumed && order == "W" && d.DrawTerminal && d.PagingQueue);
  } }
int main() { level_one(); level_two(); budget(); teardown(); puts("DEFER-MAP: PASS"); }
'''


class DeferMapWait(unittest.TestCase):
    def replay(self, mutate=lambda text: text):
        found = functions(SCREEN); found.update(functions(RUNTIME)); found.update(functions(mutate(GPUVA)))
        # these two run the real code up to and including the settle; the
        # rest (uploads, proofs, the escape) needs a whole device
        for name, call in (('submit', 'S'), ('copy_escape', 'E')):
            settle = re.search(r'if ?\(!AdmissionUmdGpuvaSettlePaging\([^;]*;', found[name])
            end = settle.end() if settle else re.search(r'\breturn 0;', found[name]).end()
            found[name] = found[name][:end] + ' order += "' + call + '"; use(); return 1; }'
        names = ('find_slot', 'allocation_handle', 'qpc_us', 'qpc_at_least_10ms', 'paging_mark',
                 'paging_defer_reached', 'wait_paging_at', 'settle_paging', 'AdmissionUmdGpuvaSettlePaging', 'defer_allowed',
                 'defer_map', 'defer_residency', 'wait_paging', 'trim_residency_with', 'trim_residency',
                 'residency_request', 'resident_before_map', 'map_va', 'alias_reserve', 'map_va_at', 'free_va',
                 'translate_handles', 'release_copies', 'make_resident', 'touch_device', 'copy_escape',
                 'restore_residency', 'AdmissionUmdGpuvaRestoreCpuMapResidency', 'submit',
                 'AdmissionUmdScreenFind', 'AdmissionUmdScreenHasLiveSources', 'AdmissionUmdScreenDestroyBuffer',
                 'AdmissionUmdScreenFinalize', 'AdmissionUmdRuntimeDeviceDestroyKernelContext',
                 'AdmissionUmdRuntimeDeviceFinalize')
        self.assertEqual([n for n in names if n not in found], [])
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'replay.cpp'; exe = Path(tmp) / 'replay'
            src.write_text(BODY.replace('@@FUNCS@@', '\n'.join(found[n] for n in names)))
            built = subprocess.run(['clang++', '-std=c++17', '-D_WIN64', '-DD3D12_PAGING_SETTLE_REAL', '-include',
                                    str(ROOT / 'tests/d3d12_wait_disabled_fixture.h'), '-w', '-pthread',
                                    '-fsanitize=address,undefined', '-I', str(UMD), '-I', str(UMD.parent / 'include'),
                                    '-I', str(ROOT / 'drivers/apple-agx/mesa/winsys'), str(src), '-o', str(exe)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            return subprocess.run([str(exe)], text=True, capture_output=True, timeout=120)

    def test_every_use_follows_the_map(self):
        ran = self.replay()
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIn('DEFER-MAP: PASS', ran.stdout)

    def test_the_replay_notices_a_missing_wait(self):
        for reason in ('SUBMIT', 'TOUCH', 'COPY', 'TRIM', 'FREE_VA'):
            call = re.compile(r'if ?\(!AdmissionUmdGpuvaSettlePaging\(device, ?ADMISSION_UMD_SETTLE_' + reason + r'\)\) return [^;]*;')
            self.assertEqual(len(call.findall(GPUVA)), 1)
            self.assertNotEqual(self.replay(lambda text: call.sub('', text)).returncode, 0, reason)
        restore = 'if(!handle) return AdmissionUmdGpuvaSettlePaging(device,ADMISSION_UMD_SETTLE_RESTORE);'
        self.assertEqual(GPUVA.count(restore), 1)
        self.assertNotEqual(self.replay(lambda text: text.replace(restore, 'if(!handle) return 1;')).returncode, 0)

    def test_a_spare_is_never_deferred(self):
        # else the next submission waits for the paging of a buffer it does not use
        ask = 'AdmissionUmdWaitOutside(device, -1)'
        self.assertEqual(GPUVA.count(ask), 1)
        self.assertNotEqual(self.replay(lambda text: text.replace(ask, 'true')).returncode, 0)

    def test_no_kernel_call_that_needs_a_map_is_unordered(self):
        """Every function that hands a VA or an allocation to Windows settles
        first itself, or runs only after a function that did."""
        after = {
            # called by submit(), after its settle
            'native_held_ready': 'submit', 'g4_preflight': 'submit',
            # touch_device() runs first on every path
            'AdmissionUmdGpuvaValidateCpuPoolMap': 'touch_device',
            # rehome: from native_held_ready or ValidateCpuPoolMap
            'placement_query': 'touch_device', 'evict_now': 'touch_device',
            # DWM (never a D3D12 owner), KMD-owned scenes, receipts: no buffer VA
            'AdmissionUmdGpuvaFrameArm': None, 'private_escape': None,
            'AdmissionUmdGpuCompletionDrain': None, 'gpu_timestamps': None,
            # CPU staging allocation, which has no GPU VA; transfer_slot's copies settle
            'staging_unchanged': None, 'transfer_slot': None,
        }
        call = re.compile(r'pfn(?:Escape|SubmitCommand|FreeGpuVirtualAddress|Evict|Deallocate|Lock)Cb\(')
        settle = re.compile(r'if ?\(!(?:AdmissionUmdGpuvaSettlePaging|settle_paging)\(')
        found = functions(GPUVA)
        for name, text in found.items():
            hit = call.search(text)
            if not hit or name in after:
                continue
            first = settle.search(text)
            self.assertTrue(first and first.start() < hit.start(), name + ' is not ordered after a pending map')
        for text, use in ((found['submit'], 'transfer_held('), (found['submit'], 'native_held_ready('),
                          (found['AdmissionUmdGpuvaRestoreCpuMapResidency'], 'restore_residency(device'),
                          (functions(SCREEN)['AdmissionUmdScreenDestroyBuffer'], 'pfnEvictCb('),
                          (functions(SCREEN)['AdmissionUmdScreenDestroyBuffer'], 'pfnDeallocateCb(')):
            self.assertLess(settle.search(text).start(), text.index(use), use)


if __name__ == '__main__':
    unittest.main()
