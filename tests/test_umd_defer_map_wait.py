"""DEFER-MAP (APPLE_AGX_DEFER_MAP_WAIT): a new buffer's map returns before its
paging fence; every use of the buffer waits for that fence first.

WHAT REAL BUG WILL THIS CATCH? A GPU submission, copy escape, trim, VA free,
CPU map or deallocation that reaches Windows while the page tables of a new
buffer are still being written; a failed fence that is forgotten once the
creation has returned; a buffer another device can see being deferred.
The replay runs the driver's own functions against a paging queue model."""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd/src'
GPUVA = (UMD / 'umd_gpuva_windows.c').read_text()
SCREEN = (UMD / 'umd_win32_screen.c').read_text()


def functions(text):
    """name -> source of every function defined at column 0"""
    found = {}
    for m in re.finditer(r'(?m)^(?:static |extern )?[A-Za-z_][\w \*]*?\b(\w+)\([^;{}]*\)\s*\{', text):
        start = text.index('{', m.end() - 1); depth = 1; end = start + 1
        while depth:
            depth += (text[end] == '{') - (text[end] == '}'); end += 1
        found[m.group(1)] = text[m.start():end]
    return found


BODY = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#include "umd_va_alias.h"
typedef int HRESULT, BOOL; typedef unsigned UINT, D3DKMT_HANDLE; typedef int LONG;
typedef unsigned long long ULONGLONG, UINT64; typedef long long LONGLONG, LONG64;
typedef uintptr_t ULONG_PTR; typedef void *HANDLE;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_PENDING ((HRESULT)0x8000000Au)
#define E_FAIL ((HRESULT)0x80004005u)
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
  ADMISSION_UMD_SETTLE_DESTROY };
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
struct D3DDDI_MAKERESIDENT { D3DKMT_HANDLE hPagingQueue; UINT NumAllocations; const D3DKMT_HANDLE *AllocationList; const UINT *PriorityList; ULONGLONG PagingFenceValue; };
struct PROT { UINT Write:1; UINT Execute:1; };
struct D3DDDI_MAPGPUVIRTUALADDRESS { D3DKMT_HANDLE hPagingQueue; ULONGLONG BaseAddress; D3DKMT_HANDLE hAllocation; ULONGLONG OffsetInPages, SizeInPages; PROT Protection; ULONGLONG VirtualAddress, PagingFenceValue; };
struct D3DDDICB_FREEGPUVIRTUALADDRESS { ULONGLONG BaseAddress, Size; };
struct D3DDDICB_SUBMITCOMMAND { ULONGLONG Commands; UINT CommandLength, BroadcastContextCount; HANDLE BroadcastContext[1]; void *pPrivateDriverData; UINT PrivateDriverDataSize, RenderCBSequence; };
struct APPLE_AGX_G4_TOUCH { unsigned Magic, Bytes; };
struct ADMISSION_UMD_SCREEN_BUFFER { uint64_t Token; BOOL Active, Transition, Resident, Borrowed, Direct; UINT Flags; D3DKMT_HANDLE KernelAllocation; uint64_t CanonicalGpuVa, TrimRecency; };
struct CB { HRESULT (*pfnMakeResidentCb)(void *, D3DDDI_MAKERESIDENT *); HRESULT (*pfnMapGpuVirtualAddressCb)(void *, D3DDDI_MAPGPUVIRTUALADDRESS *);
  HRESULT (*pfnFreeGpuVirtualAddressCb)(void *, D3DDDICB_FREEGPUVIRTUALADDRESS *); HRESULT (*pfnSubmitCommandCb)(void *, D3DDDICB_SUBMITCOMMAND *); void *pfnSignalSynchronizationObjectFromGpu2Cb; };
struct ADMISSION_UMD_DEVICE { UINT Magic; uint64_t NextRenderFence; ADMISSION_UMD_SCREEN_BUFFER ScreenBuffers[4]; SRWLOCK ScreenBufferLock; CB *KernelCallbacks;
  struct { void *handle; } RuntimeDevice; D3DKMT_HANDLE PagingQueue, PagingSyncObject, RenderSyncObject; volatile UINT64 *PagingFenceAddress; HANDLE KernelContext;
  volatile LONG RenderCbSequence; BOOL DrawTerminal, ScreenClosing; HRESULT GpuvaFailure; uint64_t PagingWaitToken, PagingDeferToken;
  BOOL PagingDefer; volatile LONG64 PagingDeferPending, PagingDeferDone; volatile LONG PagingDeferOpen, PagingDeferTotal, PagingDeferWaits; volatile LONG64 PagingDeferWaitMicros;
  ADMISSION_UMD_VA_ALIAS VaAliases[4]; UINT VaAliasCount, VaAliasCapacity; };
/* One paging queue: operations complete in order, at a CPU wait or on
 * advance(). A use of a VA whose map is incomplete is the bug. */
static std::string order; static volatile UINT64 completed, queued; static bool fail_wait, refuse_map;
static std::atomic<unsigned> early;
static HRESULT make(void *, D3DDDI_MAKERESIDENT *r) { order += "R"; r->PagingFenceValue = ++queued; return E_PENDING; }
static HRESULT map(void *, D3DDDI_MAPGPUVIRTUALADDRESS *m) { order += "M"; m->VirtualAddress = m->BaseAddress; m->PagingFenceValue = ++queued; return refuse_map ? E_FAIL : E_PENDING; }
static void use() { if (completed < queued) ++early; }
static HRESULT unmap(void *, D3DDDICB_FREEGPUVIRTUALADDRESS *) { order += "F"; use(); return S_OK; }
static HRESULT kick(void *, D3DDDICB_SUBMITCOMMAND *) { order += "S"; use(); return S_OK; }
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
static HRESULT residency_request(ADMISSION_UMD_DEVICE *device, D3DDDI_MAKERESIDENT *request, D3DKMT_HANDLE *, UINT count, UINT *) {
  *request = {}; request->NumAllocations = count; return device->KernelCallbacks->pfnMakeResidentCb(nullptr, request); }
@@FUNCS@@
static CB cb = {make, map, unmap, kick, (void *)1};
static void reset(ADMISSION_UMD_DEVICE *d, BOOL on) {
  *d = {}; d->Magic = ADMISSION_UMD_DEVICE_MAGIC; d->KernelCallbacks = &cb; d->PagingQueue = 3; d->PagingSyncObject = 9; d->RenderSyncObject = 8;
  d->KernelContext = (void *)1; d->PagingDefer = on; d->PagingFenceAddress = &completed;
  for (UINT i = 0; i < 4; ++i) { d->ScreenBuffers[i] = {}; d->ScreenBuffers[i].Token = 7 + i; d->ScreenBuffers[i].Active = 1; d->ScreenBuffers[i].KernelAllocation = 0x40 + i; }
  completed = queued = 0; early = 0; fail_wait = false; rejects = 0; receipt.clear(); order.clear(); }
/* the winsys bind: map, then wait_paging when the map returned a fence */
static int bind(ADMISSION_UMD_DEVICE *d, uint64_t token) {
  uint64_t fence = 0; const int mapped = map_va(d, token, token << 20, 16, AGX_GPUVA_MAP_WRITE, &fence);
  return (mapped == 1 || mapped == 2) && (!fence || wait_paging(d, fence)); }
int main() {
  ADMISSION_UMD_DEVICE d;
  /* off: exactly the old order, nothing recorded */
  reset(&d, FALSE); assert(bind(&d, 7) && order == "RWMW" && completed == 2);
  assert(AdmissionUmdGpuvaSettlePaging(&d, ADMISSION_UMD_SETTLE_SUBMIT) && order == "RWMW");
  assert(!d.PagingDeferPending && !d.PagingDeferDone && !d.PagingDeferTotal && receipt.empty());
  /* on: residency is still waited before the map, the map is not; the next
   * creation's residency wait covers it (one queue, in order) */
  reset(&d, TRUE); assert(bind(&d, 7) && order == "RWM" && completed == 1 && d.PagingDeferOpen == 1);
  assert(bind(&d, 8) && order == "RWMRWM" && completed == 3 && d.PagingDeferOpen == 1);
  assert(receipt.size() == 7 && receipt[0] == 2 && receipt[1] == 1 && receipt[2] > 0);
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
  puts("DEFER-MAP: PASS");
}
'''


class DeferMapWait(unittest.TestCase):
    def replay(self, mutate=lambda text: text):
        found = functions(mutate(GPUVA))
        names = ('find_slot', 'allocation_handle', 'qpc_us', 'qpc_at_least_10ms', 'paging_mark',
                 'paging_defer_reached', 'wait_paging_at', 'AdmissionUmdGpuvaSettlePaging', 'defer_map',
                 'wait_paging', 'resident_before_map', 'map_va', 'free_va', 'touch_device')
        self.assertEqual([n for n in names if n not in found], [])
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / 'replay.cpp'; exe = Path(tmp) / 'replay'
            src.write_text(BODY.replace('@@FUNCS@@', '\n'.join(found[n] for n in names)))
            built = subprocess.run(['clang++', '-std=c++17', '-D_WIN64', '-DD3D12_PAGING_SETTLE_REAL', '-include',
                                    str(ROOT / 'tests/d3d12_wait_disabled_fixture.h'), '-w', '-pthread',
                                    '-fsanitize=address,undefined', '-I', str(UMD), str(src), '-o', str(exe)],
                                   text=True, capture_output=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            return subprocess.run([str(exe)], text=True, capture_output=True, timeout=120)

    def test_every_use_follows_the_map(self):
        ran = self.replay()
        self.assertEqual(ran.returncode, 0, ran.stderr)
        self.assertIn('DEFER-MAP: PASS', ran.stdout)

    def test_the_replay_notices_a_missing_wait(self):
        for reason in ('TOUCH', 'FREE_VA'):
            call = re.compile(r'if ?\(!AdmissionUmdGpuvaSettlePaging\(device, ?ADMISSION_UMD_SETTLE_' + reason + r'\)\) return 0;')
            self.assertEqual(len(call.findall(GPUVA)), 1)
            self.assertNotEqual(self.replay(lambda text: call.sub('', text)).returncode, 0, reason)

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
        settle = re.compile(r'if ?\(!AdmissionUmdGpuvaSettlePaging\(')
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
