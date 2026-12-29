"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

A refused creation held the D3D12 owner's lock for up to three seconds (the
kernel's own wait, then the retries), and replay and Present stood still with
it. A creation between executions now leaves the lock for pfnAllocateCb and for
its sleeps. Each case is one assumption that makes this safe, run with real
threads under ThreadSanitizer and AddressSanitizer on the real lock helpers,
class buffer creation, slot table, native device, GPU VA space and creation
transaction; only the kernel callbacks and the clock's surroundings are fakes.
The mutations show that each case can fail.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

import umd_slot_mock
from bounded_run import bounded_run
from test_g4_bo_cache import SRC, function
from test_umd_staging_write_watch import function as umd_function

ROOT = Path(__file__).resolve().parents[1]
DRIVER = ROOT / 'drivers/apple-agx'
WINSYS = DRIVER / 'mesa/winsys'
UNITS = [WINSYS / n for n in ('agx_win32_native_device.c', 'agx_win32_native_bo.c', 'agx_win32_construction_address.c',
                              'agx_win32_screen.c', 'agx_win32_transport.c', 'agx_win32_gpuva.c')] + [
    DRIVER / 'render-admission/src/render_win32_transport.c', DRIVER / 'render-admission/src/render_allocation.c',
    DRIVER / 'shared/src/apple_agx_win32_abi.c']

PROGRAM = r'''
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <thread>
#include <vector>
extern "C" {
#include "render_win32_transport.h"
#include "apple_agx_win32_device_info.h"
#include "agx_win32_native_device.h"
#include "agx_win32_gpuva.h"
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "case %d line %d: %s\n", at_case, __LINE__, #x); std::_Exit(1); } } while (0)
static int at_case;
using UINT=unsigned;using LONG=int;using BOOL=int;using BYTE=unsigned char;using SIZE_T=size_t;using HRESULT=int;
using DWORD=unsigned;using HANDLE=void *;using ULONG_PTR=uintptr_t;using D3DKMT_HANDLE=unsigned;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define E_FAIL ((int)0x80004005u)
#define E_OUTOFMEMORY ((int)0x8007000eu)
#define FAILED(h) ((h)<0)
#define SUCCEEDED(h) ((h)>=0)
#define MAXUINT32 0xffffffffu
#define ADMISSION_UMD_DEVICE_MAGIC 55u
#define MEM_COMMIT 1u
#define MEM_RESERVE 2u
#define MEM_WRITE_WATCH 4u
#define MEM_RELEASE 8u
#define PAGE_READWRITE 1u
#define D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE ADMISSION_WIN32_ALLOCATION_STAGING_CPUVISIBLE
#define D3DDDIFMT_A8 ADMISSION_WIN32_ALLOCATION_FORMAT_A8
#define ZeroMemory(p,n) memset(p,0,n)
#define CopyMemory(d,s,n) memcpy(d,s,n)
#define ARRAYSIZE(a) (sizeof(a)/sizeof(a[0]))
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define __inline inline
/* The critical section of the owner and the slot lock. */
static std::atomic<DWORD> ids{1};
static DWORD GetCurrentThreadId() { static thread_local DWORD id = ids++; return id; }
struct CRITICAL_SECTION { std::recursive_mutex m; HANDLE OwningThread = nullptr; LONG RecursionCount = 0; };
static void EnterCriticalSection(CRITICAL_SECTION *c) { c->m.lock(); c->OwningThread = (HANDLE)(ULONG_PTR)GetCurrentThreadId(); ++c->RecursionCount; }
static void LeaveCriticalSection(CRITICAL_SECTION *c) { if (!--c->RecursionCount) c->OwningThread = nullptr; c->m.unlock(); }
static void InterlockedIncrement(volatile LONG *v) { __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST); }
static void InterlockedDecrement(volatile LONG *v) { __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST); }
typedef std::shared_mutex SRWLOCK;
static void AcquireSRWLockShared(SRWLOCK *l){l->lock_shared();}
static void ReleaseSRWLockShared(SRWLOCK *l){l->unlock_shared();}
static void AcquireSRWLockExclusive(SRWLOCK *l){l->lock();}
static void ReleaseSRWLockExclusive(SRWLOCK *l){l->unlock();}
struct D3DDDI_ALLOCATIONINFO {void *pPrivateDriverData;UINT PrivateDriverDataSize,VidPnSourceId,hAllocation;};
struct D3DDDICB_ALLOCATE {void *hResource;UINT NumAllocations;D3DDDI_ALLOCATIONINFO *pAllocationInfo;};
struct D3DDDICB_DEALLOCATE {UINT NumAllocations;const UINT *HandleList;};
struct CB {HRESULT (*pfnAllocateCb)(void*,D3DDDICB_ALLOCATE*);HRESULT (*pfnDeallocateCb)(void*,D3DDDICB_DEALLOCATE*);};
struct ADMISSION_UMD_SCREEN_BUFFER {
 APPLE_AGX_U64 Token; const void *NativeBo; UINT NextFree,NextByToken,NextByNative;
 APPLE_AGX_U64 Serial,Bytes,Alignment;
 BOOL Active,Transition,Borrowed,WriteWatch,HeapStaging,SystemDirect;
 UINT KernelAllocation,StagingAllocation,ClassId,Flags;
 BYTE *PrivateStaging;
};
@@SLOTS@@
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) AdmissionUmdSlotCount(&(d)->ScreenBuffers)
struct ADMISSION_UMD_DEVICE {
 UINT Magic=ADMISSION_UMD_DEVICE_MAGIC;CB *KernelCallbacks;struct {void *handle;} RuntimeDevice={};
 SRWLOCK ScreenBufferLock;BOOL ScreenClosing=0,DrawTerminal=0,HeapStaging=1,DirectCpuPool=1;
 void (*CreateOutside)(int)=nullptr;
 APPLE_AGX_U64 NextScreenToken=0,NextScreenSerial=0;
 HRESULT LastScreenError=0;ADMISSION_UMD_SLOT_TABLE ScreenBuffers={};
};
static AGX_WIN32_BUFFER_CLASS_INFO cls;
static const AGX_WIN32_BUFFER_CLASS_INFO *AdmissionUmdScreenClass(ADMISSION_UMD_DEVICE *,UINT){return &cls;}
static void AdmissionUmdScreenTakeSlot(ADMISSION_UMD_DEVICE *d,ADMISSION_UMD_SCREEN_BUFFER *s,APPLE_AGX_U64 t){AdmissionUmdSlotTake(&d->ScreenBuffers,s,t);}
static void AdmissionUmdDiagnostic(const char*,HRESULT,const UINT*,size_t){}
static void AdmissionUmdScreenMemoryRefusal(ADMISSION_UMD_DEVICE*,HRESULT,APPLE_AGX_U64,UINT,UINT,APPLE_AGX_U64,UINT,UINT){}
static void *VirtualAlloc(void*,SIZE_T,UINT,UINT){return calloc(1,1);}
static int VirtualFree(void *p,SIZE_T,UINT){free(p);return 1;}
@@SCREEN@@
/* The kernel: a creation of the thread named by `held` waits inside the call
 * until the case lets it go; `refusals` of them then fail. */
static std::mutex kernel_lock; static std::set<UINT> kernel_live; static UINT kernel_next;
static thread_local bool held; static std::atomic<int> inside, calls, refusals; static std::atomic<bool> go, keep;
static HRESULT kernel_allocate(void*,D3DDDICB_ALLOCATE *r) {
 if (held) { ++calls; ++inside; while (!go) std::this_thread::yield(); --inside;
  if (refusals > 0) { --refusals; return E_OUTOFMEMORY; } }
 std::lock_guard<std::mutex> l(kernel_lock); r->pAllocationInfo->hAllocation=++kernel_next; kernel_live.insert(kernel_next); return S_OK;
}
static HRESULT kernel_free(void*,D3DDDICB_DEALLOCATE *r) {
 if (keep) return E_FAIL;
 std::lock_guard<std::mutex> l(kernel_lock); CHECK(kernel_live.erase(*r->HandleList)==1); return S_OK; }
static size_t live_allocations() { std::lock_guard<std::mutex> l(kernel_lock); return kernel_live.size(); }
/* The owner's lock and what leaves it. */
struct AGX_D3D12_OWNER { CRITICAL_SECTION Lock; volatile LONG CreatesOutside = 0; HANDLE SpareWake = nullptr;
 struct { unsigned CodeSpareCount, CodeSpareWanted; int64_t CodeSpareUntil; } Backend = {}; }; /* tests/test_code_spares.py */
static int64_t os_time_get_nano() { return std::chrono::steady_clock::now().time_since_epoch().count(); }
static void SetEvent(HANDLE) {}
@@OWNER@@
/* The creation transaction of agx_bo_create. */
#define APPLE_AGX_GPUVA_WINSYS 1
@@LIMITS@@
struct agx_bo { size_t size; unsigned flags; int refcnt; const char *label; };
struct windows_bo;
struct AGX_WIN32_ASAHI_BACKEND { AGX_WIN32_NATIVE_DEVICE Buffers; int Failed, Closing; unsigned LiveBos; void *UnpublishedBo;
 int64_t CreateShortUntil; AGX_WIN32_GPUVA_SPACE Gpuva; void *Cache[8]; APPLE_AGX_U32 CacheCount; APPLE_AGX_U64 CacheBytes; };
struct windows_bo { agx_bo Base; AGX_WIN32_NATIVE_BO Backing; AGX_WIN32_ASAHI_BACKEND *Backend; windows_bo *NextUnpublished;
 AGX_WIN32_GPUVA_BO Gpuva; int Cached, Spare; APPLE_AGX_U64 CacheStorageBytes; };
#define AGX_WIN32_ASAHI_FAIL(b, site) ((b)->Failed = (int)(site))
static void AgxWin32PerfNote(const char *) {}
static void refusal_kinds(AGX_WIN32_ASAHI_BACKEND *) {}
static unsigned code_spares_drop(AGX_WIN32_ASAHI_BACKEND *) { return 0; }
static void (*AgxWin32BoPressureHook)(unsigned,unsigned,unsigned,unsigned,unsigned);
static void (*AgxWin32BatchRefusalHook)(unsigned,unsigned,unsigned,unsigned);
static void (*AgxWin32CreateOutsideHook)(int) = owner_create_outside;
static void AgxWin32AsahiDrainPendingVa(AGX_WIN32_ASAHI_BACKEND *) {}
static std::atomic<int> sleeps;
static void os_time_sleep(int64_t us) { ++sleeps; std::this_thread::sleep_for(std::chrono::microseconds(us)); }
static int dispose(windows_bo *bo) {
 if (AgxWin32NativeDeviceDestroyBo(&bo->Backend->Buffers,&bo->Backing)!=AgxWin32NativeDeviceSuccess) return 0;
 free(bo); return 1; }
@@WINSYS@@
/* One device. The fences of its submissions end when `ended` reaches them. */
static std::atomic<uint64_t> ended;
struct Device {
 AGX_D3D12_OWNER owner; ADMISSION_UMD_DEVICE umd; CB cb{kernel_allocate,kernel_free}; AGX_WIN32_SCREEN screen; AGX_WIN32_ASAHI_BACKEND b;
 Device() {
  inside=calls=refusals=sleeps=0; go=keep=false; ended=0; held=false; { std::lock_guard<std::mutex> l(kernel_lock); kernel_live.clear(); }
  umd.KernelCallbacks=&cb; umd.CreateOutside=owner_create_outside;
  AGX_WIN32_DEVICE_INFO info; memset(&info,0,sizeof(info)); info.Magic=AGX_WIN32_DEVICE_INFO_MAGIC; info.Version=AGX_WIN32_DEVICE_INFO_VERSION;
  info.Bytes=sizeof(info); info.BootGeneration=1; info.GpuGeneration=13; info.GpuVariant=AgxWin32GpuG13G; info.PageBytes=0x4000;
  info.ClassCount=AGX_WIN32_BUFFER_CLASS_COUNT;
  for (unsigned i=0;i<AGX_WIN32_BUFFER_CLASS_COUNT;++i) { auto &c=info.Classes[i]; c.ClassId=i+1; c.MinimumAlignment=0x4000; c.MaximumBytes=256u<<20;
   c.Flags=AppleAgxWin32BufferCpuRead|AppleAgxWin32BufferCpuWrite|AppleAgxWin32BufferGpuRead|AppleAgxWin32BufferGpuWrite; }
  cls=info.Classes[0]; static AGX_WIN32_DEVICE_INFO reported; reported=info;
  AGX_WIN32_WINSYS_OPERATIONS transport={}; transport.CreateBuffer=[](void*,unsigned long long,unsigned,unsigned long long*){return 0;};
  transport.MapBuffer=[](void*,unsigned long long,unsigned long long,unsigned long long,unsigned,void**){return 0;};
  transport.UnmapBuffer=[](void*,unsigned long long){return 0;}; transport.SubmitClear=[](void*,const AGX_WIN32_CLEAR_REQUEST*,unsigned*){return 0;};
  transport.WaitFence=[](void*,unsigned,unsigned){return 1;}; transport.RetireFence=[](void*,unsigned){return 1;};
  transport.DestroyBuffer=[](void *c,unsigned long long token) { auto *u=(ADMISSION_UMD_DEVICE*)c; UINT handle;
   { std::unique_lock<SRWLOCK> l(u->ScreenBufferLock); auto *s=AdmissionUmdSlotFind(&u->ScreenBuffers,token); if(!s || s->Transition) return 0;
     s->Transition=TRUE; handle=s->KernelAllocation; }
   D3DDDICB_DEALLOCATE d={1,&handle}; const bool freed=SUCCEEDED(kernel_free(nullptr,&d));
   std::unique_lock<SRWLOCK> l(u->ScreenBufferLock); auto *s=AdmissionUmdSlotFind(&u->ScreenBuffers,token);
   if(!freed) { s->Transition=FALSE; return 0; } AdmissionUmdSlotRelease(&u->ScreenBuffers,s); return 1; };
  static const AGX_WIN32_GPUVA_OPS none={}; AGX_WIN32_SCREEN_OPERATIONS ops={}; ops.GpuvaOps=&none; ops.QueryDevice=[](void*,AGX_WIN32_DEVICE_INFO *i){*i=reported;return 1;};
  ops.CreateClassBuffer=[](void *c,APPLE_AGX_U32 k,APPLE_AGX_U64 n,APPLE_AGX_U64 a,APPLE_AGX_U32 f,APPLE_AGX_U64 *t){
   return AdmissionUmdScreenCreateClassBufferImpl(c,k,n,a,f,t,0);};
  CHECK(AgxWin32ScreenInitialize(&screen,&umd,7,&transport,&ops)==AgxWin32ScreenSuccess);
  memset(&b,0,sizeof(b));
  CHECK(AgxWin32NativeDeviceInitialize(&b.Buffers,&screen,0x100000000ull,7)==AgxWin32NativeDeviceSuccess);
  b.Gpuva.Ops.QueryRender=[](void*,uint64_t f){return (int)(ended>=f);}; b.Gpuva.Ops.WaitRender=[](void*,uint64_t f){return (int)(ended>=f);};
  b.Gpuva.Ops.Evict=[](void*,const uint64_t*,unsigned){return 1;};
 }
 ~Device() { AdmissionUmdSlotTableFree(&umd.ScreenBuffers); free(b.Gpuva.Held); }
 /* depth 2: the caller holds the lock already, as a replay does */
 windows_bo *create(int depth=1) {
  for (int i=0;i<depth;++i) EnterCriticalSection(&owner.Lock);
  windows_bo *bo; { OwnerCreateOutside outside(&owner); bo=create_bo(&b); CHECK(owner.Lock.RecursionCount==depth); }
  CHECK(!t_create_outside);
  for (int i=0;i<depth;++i) LeaveCriticalSection(&owner.Lock);
  return bo; }
 windows_bo *create_held(int depth=1) { held=true; windows_bo *bo=create(depth); held=false; return bo; }
 void destroy(windows_bo *bo) { EnterCriticalSection(&owner.Lock); CHECK(dispose(bo)); LeaveCriticalSection(&owner.Lock); }
 bool resolves(windows_bo *bo) { APPLE_AGX_U64 a=0; EnterCriticalSection(&owner.Lock);
  const bool ok=AgxWin32NativeDeviceResolveBo(&b.Buffers,&bo->Backing,0,0x4000,&a)==AgxWin32NativeDeviceSuccess; LeaveCriticalSection(&owner.Lock); return ok && a; }
 bool lock_is_free() { const bool got=owner.Lock.m.try_lock(); if (got) owner.Lock.m.unlock(); return got; }
 static windows_bo *create_bo(AGX_WIN32_ASAHI_BACKEND *b) {
  const unsigned cls=AgxWin32BufferClassGeneral, align=0x10000, access=AppleAgxWin32BufferCpuWrite|AppleAgxWin32BufferGpuRead;
  const size_t bytes=0x10000; const int64_t timed_start=os_time_get_nano();
  windows_bo *bo=(windows_bo *)calloc(1,sizeof(*bo)); bo->Backend=b;
@@TRANSACTION@@
  bo->Base.size=bytes; return bo; }
};
static void until(std::atomic<int> &v,int n) { for (int i=0;v<n;++i) { CHECK(i<20000); std::this_thread::sleep_for(std::chrono::microseconds(250)); } }
#define LOCKED(d) for (bool once=(EnterCriticalSection(&(d).owner.Lock),true); once; once=false, LeaveCriticalSection(&(d).owner.Lock))

/* 1: two threads create: both are in the kernel at once and get their own identity. */
static void two_creators() {
 Device d; windows_bo *made[2];
 std::thread a([&]{made[0]=d.create_held();}), b([&]{made[1]=d.create_held();});
 until(inside,2); CHECK(d.owner.CreatesOutside==2); go=true; a.join(); b.join();
 CHECK(made[0] && made[1] && !d.owner.CreatesOutside);
 CHECK(made[0]->Backing.ConstructionSerial!=made[1]->Backing.ConstructionSerial);
 CHECK(made[0]->Backing.Buffer.Transport.Token!=made[1]->Backing.Buffer.Transport.Token);
 CHECK(d.resolves(made[0]) && d.resolves(made[1]));
 d.destroy(made[0]); CHECK(d.resolves(made[1])); d.destroy(made[1]); CHECK(!live_allocations());
}
/* 2: others are created and destroyed meanwhile, the slot table grows: the waiting slot stays. */
static void destroy_during_the_wait() {
 Device d; windows_bo *other=d.create(), *made; std::thread a([&]{made=d.create_held();}); until(inside,1);
 d.destroy(other); std::vector<windows_bo *> more; for (int i=0;i<1100;++i) { more.push_back(d.create()); CHECK(more.back()); }
 go=true; a.join(); CHECK(made && d.resolves(made)); for (auto *bo:more) d.destroy(bo);
 CHECK(d.resolves(made) && live_allocations()==1); d.destroy(made); CHECK(!live_allocations());
}
/* 3: the device fails in the call (kept or freed exactly once, for two at once), and in a sleep. */
static void device_lost() {
 for (int refuse=0;refuse<2;++refuse) {
  Device d; windows_bo *made[2]; std::thread a([&]{made[0]=d.create_held();}), b([&]{made[1]=d.create_held();}); until(inside,2);
  LOCKED(d) d.b.Failed=1; keep=refuse; go=true; a.join(); b.join(); CHECK(!made[0] && !made[1]);
  unsigned kept=0; keep=false;
  while (d.b.UnpublishedBo) { auto *bo=(windows_bo *)d.b.UnpublishedBo; d.b.UnpublishedBo=bo->NextUnpublished; ++kept; d.destroy(bo); }
  CHECK(kept==(refuse?2u:0u) && !live_allocations());
 }
 for (int closing=0;closing<2;++closing) {
  Device d; d.b.Gpuva.Held=(uint64_t *)calloc(1,8); d.b.Gpuva.HeldCount=1; d.b.Gpuva.RenderFence=5; refusals=100; go=true;
  windows_bo *made; std::thread a([&]{made=d.create_held();}); until(sleeps,3);
  LOCKED(d) (closing?d.b.Closing:d.b.Failed)=1; a.join(); CHECK(!made && calls==1 && !live_allocations());
 }
}
/* 4: Execute and Present run during the call and the sleep, also when they retire the
 * very submission the creation waits for: its memory comes back and the creation gets it. */
static void execute_and_present() {
 Device d; windows_bo *old=d.create(), *made; old->Gpuva.Allocation=77; old->Gpuva.Bound=1;
 LOCKED(d) { old->Cached=1; old->CacheStorageBytes=0x10000; d.b.Cache[0]=old; d.b.CacheCount=1; d.b.CacheBytes=0x10000;
  d.b.Gpuva.Held=(uint64_t *)malloc(8); *d.b.Gpuva.Held=77; d.b.Gpuva.HeldCount=1; d.b.Gpuva.RenderFence=5; }
 refusals=1; std::thread a([&]{made=d.create_held();}); until(inside,1);
 LOCKED(d) LOCKED(d) CHECK(d.b.CacheCount==1); /* a replay's depth, while the kernel holds the creation */
 go=true; until(sleeps,2);
 LOCKED(d) { ended=5; CHECK(AgxWin32GpuvaRetire(&d.b.Gpuva,5)); }
 a.join(); CHECK(made && calls==2 && !d.b.Failed && !d.b.CacheCount && live_allocations()==1 && sleeps<200);
 d.destroy(made);
}
/* 5: a creation inside a replay keeps the lock, in the call and in the sleep. */
static void inside_a_replay() {
 Device d; refusals=1; windows_bo *made; std::thread a([&]{made=d.create_held(2);}); until(inside,1);
 CHECK(!d.lock_is_free() && !d.owner.CreatesOutside); go=true; a.join(); CHECK(made && sleeps==1 && d.lock_is_free()); d.destroy(made);
}
int main(int argc,char **argv) {
 void (*cases[])()={two_creators,destroy_during_the_wait,device_lost,execute_and_present,inside_a_replay};
 at_case=atoi(argv[argc-1]); cases[at_case-1](); puts("PASS"); }
'''


class CreateOutsideLock(unittest.TestCase):
    CASES = 5

    def build(self, tmp, sanitizer, mutate=None):
        text = {p: p.read_text() for p in UNITS}
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        owner = owner[owner.index('static thread_local AGX_D3D12_OWNER *t_compile_outside;'):
                      owner.index('/* SPARES: ')]
        screen = umd_function((DRIVER / 'render-admission/umd/src/umd_win32_screen.c').read_text(),
                              'AdmissionUmdScreenCreateClassBufferImpl')
        bo = SRC.read_text()
        start = bo.index('  {\n  AGX_WIN32_NATIVE_DEVICE_RESULT created=')
        parts = dict(OWNER=owner, SCREEN=screen, TRANSACTION=bo[start:bo.index('  bo->Base.dev=native;', start)],
                     SLOTS=umd_slot_mock.slot_table(),
                     LIMITS='\n'.join(l for l in (WINSYS / 'agx_win32_asahi_bo.h').read_text().splitlines()
                                      if l.startswith(('#define AGX_WIN32_PRESSURE_', '#define AGX_WIN32_CREATE_'))),
                     WINSYS='\n'.join(function(bo, n) for n in ('keep_unpublished', 'cache_in_flight', 'cache_reclaim',
                                      'create_sleep', 'create_reclaim', 'create_retry', 'bind_refused')))
        if mutate:
            name, old, new = mutate
            if name in parts:
                self.assertEqual(parts[name].count(old), 1, old)
                parts[name] = parts[name].replace(old, new)
            else:
                path = WINSYS / name
                self.assertEqual(text[path].count(old), 1, old)
                text[path] = text[path].replace(old, new)
        program = PROGRAM
        for name, value in parts.items():
            program = program.replace('@@' + name + '@@', value)
        base = ['-g', '-O1', '-fsanitize=' + sanitizer, '-DAPPLE_AGX_GPUVA_WINSYS=1', '-Wno-everything',
                '-include', str(ROOT / 'tests/d3d12_wait_disabled_fixture.h')]
        for d in (WINSYS, DRIVER / 'shared/include', DRIVER / 'render-admission/include'):
            base += ['-I', str(d)]
        objects = []
        for path, source in text.items():
            src, obj = tmp / path.name, tmp / (path.stem + '.o')
            src.write_text(source)
            built = subprocess.run(['clang', '-std=c11', *base, '-c', str(src), '-o', str(obj)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            objects.append(str(obj))
        (tmp / 'outside.cpp').write_text(program)
        built = subprocess.run(['clang++', '-std=c++17', *base, str(tmp / 'outside.cpp'), *objects, '-o', str(tmp / 'outside')],
                               capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr[:6000])
        return tmp / 'outside'

    def run_case(self, exe, number):
        # -SIGXCPU when it hangs
        return bounded_run([str(exe), str(number)], 40, capture_output=True, text=True)

    def test_each_assumption_with_real_threads(self):
        for sanitizer in ('thread', 'address,undefined'):
            with tempfile.TemporaryDirectory() as tmp:
                exe = self.build(Path(tmp), sanitizer)
                for number in range(1, self.CASES + 1):
                    with self.subTest(sanitizer=sanitizer, case=number):
                        run = self.run_case(exe, number)
                        self.assertEqual((run.returncode, run.stdout), (0, 'PASS\n'), run.stderr[:4000])

    def test_each_case_can_fail(self):
        serial = '''  created = AgxWin32NativeBoCreate(Device->Screen, ClassId, Bytes, Alignment,
                                   Flags, Bo);
'''
        for number, mutation in (
                (1, ('agx_win32_native_device.c', serial, '  APPLE_AGX_U64 early = Device->NextSerial + 1ULL;\n' + serial +
                     '  if (created == AgxWin32NativeBoSuccess) Device->NextSerial = early - 1ULL;\n')),
                (3, ('WINSYS', '  bo->NextUnpublished=(struct windows_bo *)b->UnpublishedBo;\n', '')),
                (3, ('TRANSACTION', '  if(b->Failed || b->Closing) { bind_refused(b,bo); return NULL; }\n', '')),
                (4, ('WINSYS', 'AgxWin32GpuvaFenceHeld(&b->Gpuva,oldest) && ', '')),
                (5, ('OWNER', 'owner->Lock.RecursionCount == 1 ? owner : NULL', 'owner'))):
            with self.subTest(case=number, mutation=mutation[1][:50]), tempfile.TemporaryDirectory() as tmp:
                run = self.run_case(self.build(Path(tmp), 'thread', mutation), number)
                self.assertNotEqual(run.returncode, 0)
                self.assertRegex(run.stderr, 'case %d line|ThreadSanitizer' % number)
                self.assertNotIn('Initialize', run.stderr)


if __name__ == '__main__':
    unittest.main()
