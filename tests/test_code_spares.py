"""APPLE_AGX_D3D12_CODE_SPARES: empty shader packs made ahead of a replay (agx_win32_shader_code.h).

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
1. a pack given out twice, given out without its CPU map, or written after a
   submission may read it: the GPU runs wrong code;
2. a replay or Present that stands still while the thread of the spares waits
   in the kernel (creation, paging wait or lock): then the spares cost what
   they should save;
3. spares kept while an allocation of the program was refused, or refilled at
   once in its place, or a thread woken by every execution of the pause;
4. a refused spare that retries or ends the device;
5. a thread that uses the owner after its end, or a spare that is not released;
6. a switch that is on when absent, or unbounded;
7. a map proven while the GPU works: that proof waits for the GPU with the
   owner's lock held, so a Present would stand behind every job in flight;
8. an end that waits for the thread itself: an application that releases its
   device in DllMain holds the loader lock, which a thread needs to start and to
   exit, and the process hangs (agx_d3d12_worker.h). Nor may the thread outlive
   the module, or wait at process exit for a thread that was killed.
The driver's own thread, lock helpers, refill, placement and drop run with real
threads under ThreadSanitizer and AddressSanitizer; kernel, clock and buffer
creation are fakes. The mutations show that each case can fail.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from bounded_run import bounded_run
from g3_vidmm_replay import body

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'

PROGRAM = r'''
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>
static int at_case;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "case %d line %d: %s\n", at_case, __LINE__, #x); std::_Exit(1); } } while (0)
typedef unsigned UINT, DWORD; typedef int LONG, HRESULT, BOOL; typedef void *HANDLE; typedef uintptr_t ULONG_PTR; typedef unsigned long long ULONGLONG;
#define S_OK 0
#define TRUE 1
#define FALSE 0
#define WINAPI
#define INFINITE 0xffffffffu
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define APPLE_AGX_GPUVA_WINSYS 1
static std::atomic<DWORD> ids{1};
static DWORD GetCurrentThreadId() { static thread_local DWORD id = ids++; return id; }
struct CRITICAL_SECTION { std::recursive_timed_mutex m; std::atomic<HANDLE> OwningThread{nullptr}; LONG RecursionCount = 0; };
static void EnterCriticalSection(CRITICAL_SECTION *c) { c->m.lock(); c->OwningThread = (HANDLE)(ULONG_PTR)GetCurrentThreadId(); ++c->RecursionCount; }
static void LeaveCriticalSection(CRITICAL_SECTION *c) { if (!--c->RecursionCount) c->OwningThread = nullptr; c->m.unlock(); }
static LONG InterlockedIncrement(volatile LONG *v) { return __atomic_add_fetch(v, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedDecrement(volatile LONG *v) { return __atomic_sub_fetch(v, 1, __ATOMIC_SEQ_CST); }
static LONG InterlockedExchange(volatile LONG *v, LONG n) { return __atomic_exchange_n(v, n, __ATOMIC_SEQ_CST); }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG n, LONG c) { __atomic_compare_exchange_n(v, &c, n, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); return c; }
/* events and threads; a thread takes the loader lock to start and to exit, as in Windows */
struct Object { bool manual, set; };
struct Handle { std::shared_ptr<Object> o; };
static std::mutex all; static std::condition_variable changed;
static std::atomic<int> objects, wakes, modules, threads, heap; static std::recursive_mutex loader; static std::atomic<int> kill_threads;
static HANDLE handle(std::shared_ptr<Object> o) { ++objects; return new Handle{o}; }
static HANDLE CreateEventW(void *, BOOL manual, BOOL set, void *) { return handle(std::make_shared<Object>(Object{manual != 0, set != 0})); }
static void set(Object &o) { std::lock_guard<std::mutex> l(all); o.set = true; changed.notify_all(); }
static void SetEvent(HANDLE h) { ++wakes; set(*((Handle *)h)->o); }
struct Exit {};
static HANDLE CreateThread(void *, size_t, DWORD (*f)(void *), void *a, DWORD, void *) { auto o = std::make_shared<Object>(Object{true, false}); ++threads;
  std::thread([=] { if (kill_threads) { set(*o); --threads; return; } loader.lock(); loader.unlock(); try { f(a); } catch (Exit) {} set(*o); --threads; }).detach(); return handle(o); }
static DWORD WaitForMultipleObjects(DWORD n, const HANDLE *h, BOOL, DWORD ms) { std::vector<std::shared_ptr<Object>> o; for (DWORD i = 0; i < n; ++i) o.push_back(((Handle *)h[i])->o);
  DWORD got = 258; std::unique_lock<std::mutex> l(all); auto ready = [&] { for (DWORD i = 0; i < n; ++i) if (o[i]->set) { if (!o[i]->manual) o[i]->set = false; got = i; return true; } return false; };
  if (ms == INFINITE) changed.wait(l, ready); else changed.wait_for(l, std::chrono::milliseconds(ms), ready); return got; }
static DWORD WaitForSingleObject(HANDLE h, DWORD ms) { return WaitForMultipleObjects(1, &h, FALSE, ms); }
static void CloseHandle(HANDLE h) { --objects; delete (Handle *)h; }
typedef void *HMODULE; typedef const wchar_t *LPCWSTR;
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4
#define HEAP_ZERO_MEMORY 8
static BOOL GetModuleHandleExW(DWORD f, LPCWSTR a, HMODULE *m) { CHECK(f == 4 && a); ++modules; *m = &modules; return TRUE; }
static BOOL FreeLibrary(HMODULE m) { CHECK(m == &modules); --modules; return TRUE; }
[[noreturn]] static void FreeLibraryAndExitThread(HMODULE m, DWORD) { loader.lock(); loader.unlock(); FreeLibrary(m); throw Exit(); }
static void *GetProcessHeap() { return nullptr; }
static void *HeapAlloc(void *, DWORD, size_t n) { ++heap; return calloc(1, n); }
static BOOL HeapFree(void *, DWORD, void *p) { --heap; free(p); return TRUE; }
@@WORKER@@
static std::atomic<int64_t> now{1000000000}; /* moved by the case */
static int64_t os_time_get_nano() { return now; }
static ULONGLONG GetTickCount64() { return (ULONGLONG)(now / 1000000); }
static const char *setting;
static DWORD GetEnvironmentVariableA(const char *n, char *o, DWORD c) { CHECK(!strcmp(n, "APPLE_AGX_D3D12_CODE_SPARES")); if (!setting) return 0;
  if (strlen(setting) >= c) return (DWORD)strlen(setting) + 1; strcpy(o, setting); return (DWORD)strlen(setting); }
static UINT told[7]; static std::atomic<int> lines;
static void AdmissionUmdDiagnostic(const char *s, HRESULT hr, const UINT *v, UINT n) { CHECK(!strcmp(s, "measure-code-spares-wait") && hr == S_OK && n == 7); memcpy(told, v, sizeof(told)); ++lines; }
/* the winsys */
#include "agx_win32_shader_code.h"
enum agx_bo_flags { AGX_BO_LOW_VA = 2, AGX_BO_EXEC = 4 };
struct AGX_WIN32_ASAHI_BACKEND;
struct agx_device { AGX_WIN32_ASAHI_BACKEND *windows_private; };
struct agx_bo { int refcnt; const char *label; void *_map; };
struct windows_bo { agx_bo Base; int Spare; AGX_WIN32_ASAHI_BACKEND *Backend; bool submitted; unsigned used; unsigned char data[65536]; };
@@HEADER@@
struct AGX_WIN32_ASAHI_BACKEND { agx_device *Native; int Failed, Closing, ShaderPackSerial; unsigned LiveBos; struct { uint64_t Submissions; } Gpuva;
  agx_bo *ShaderPack; unsigned ShaderPackUsed; uint64_t ShaderPackSubmissions; agx_bo *CodeSpares[AGX_WIN32_CODE_SPARES_MAX];
  unsigned CodeSpareCount, CodeSpareWanted; agx_bo *CodeSpareUnmapped; int (*CodeSpareIdle)(const void *); const void *CodeSpareContext; int64_t CodeSpareUntil; unsigned CodeSpareStats[AgxWin32CodeSpareStats]; };
struct ADMISSION_UMD_DEVICE {}; static std::atomic<int> busy, proofs;
static int AdmissionUmdGpuvaRenderIdle(const ADMISSION_UMD_DEVICE *) { return !busy; }
struct AGX_D3D12_OWNER { CRITICAL_SECTION Lock; ADMISSION_UMD_DEVICE Runtime; volatile LONG CreatesOutside = 0; AgxD3d12Worker *SpareThread = nullptr; HANDLE SpareWake = nullptr; volatile LONG SpareStop = 0;
  AGX_WIN32_ASAHI_BACKEND Backend = {}; };
static int owner_wait_outside(int); static void owner_create_outside(int);
/* The kernel: a call of the spare thread stops at `gate` (1 creation, 2 paging wait, 3 lock) until it is opened. */
static std::atomic<int> gate, inside, refuse, calls; static std::atomic<int> live;
static void kernel(int step) { if (!owner_wait_outside(-1)) return; if (gate == step) { inside = step; while (gate == step) std::this_thread::yield(); inside = 0; } }
static agx_bo *agx_bo_create(agx_device *d, size_t bytes, unsigned align, enum agx_bo_flags flags, const char *label) {
  auto *b = d->windows_private; const bool spare = (unsigned)flags & AGX_WIN32_BO_SPARE;
  CHECK(!align && ((unsigned)flags & ~AGX_WIN32_BO_SPARE) == (AGX_BO_EXEC | AGX_BO_LOW_VA) && spare == (owner_wait_outside(-1) != 0));
  if (spare) { ++calls; owner_create_outside(1); kernel(1); owner_create_outside(0); if (refuse) return nullptr; owner_wait_outside(1); kernel(2); owner_wait_outside(0); }
  auto *bo = (windows_bo *)calloc(1, sizeof(windows_bo)); CHECK(bytes <= sizeof(bo->data)); bo->Base.refcnt = 1; bo->Base.label = label; bo->Spare = spare; bo->Backend = b;
  ++live; ++b->LiveBos; return &bo->Base; }
static void *AgxWin32AsahiTryMap(agx_device *, agx_bo *bo) { if (!bo->_map) { owner_wait_outside(1); kernel(3); owner_wait_outside(0);
    if (owner_wait_outside(-1)) { if (busy) return nullptr; /* as AdmissionUmdGpuvaValidateCpuPoolMap */ ++proofs; } bo->_map = ((windows_bo *)bo)->data; } return bo->_map; }
static int dispose(windows_bo *bo) { CHECK(!bo->Base.refcnt); --bo->Backend->LiveBos; --live; free(bo); return 1; }
static void agx_bo_reference(agx_bo *bo) { CHECK(bo->refcnt > 0); ++bo->refcnt; }
static void agx_bo_unreference(agx_device *, agx_bo *bo) { CHECK(bo->refcnt > 0); if (!--bo->refcnt) dispose((windows_bo *)bo); }
static void AgxWin32AsahiDrainPendingVa(AGX_WIN32_ASAHI_BACKEND *) {} static unsigned cache_reclaim(AGX_WIN32_ASAHI_BACKEND *) { return 0; }
@@WINSYS@@
@@OWNER@@
struct Device {
  AGX_D3D12_OWNER owner; agx_device native; AGX_WIN32_ASAHI_BACKEND &b = owner.Backend; std::vector<agx_bo *> programs;
  explicit Device(const char *n) { native.windows_private = &b; b.Native = &native; b.ShaderPackSerial = 1; setting = n; gate = inside = refuse = calls = busy = 0; owner_spares_start(&owner); }
  void lock() { CHECK(owner.Lock.m.try_lock_for(std::chrono::seconds(20))); EnterCriticalSection(&owner.Lock); owner.Lock.m.unlock(); }
  void unlock() { AgxD3d12OwnerUnlock(&owner); }
  /* a replay: n programs are placed and written, then the GPU may read their packs */
  void execute(unsigned n) {
    lock(); std::vector<agx_bo *> packs;
    for (unsigned i = 0; i < n; ++i) { unsigned at; const size_t bytes = 6000; agx_bo *bo = AgxWin32AsahiShaderCode(&native, bytes, "Executable", &at); CHECK(bo);
      auto *w = (windows_bo *)bo; CHECK(!w->submitted && !w->Spare && !strcmp(bo->label, "Executable") && at >= w->used && at + bytes <= sizeof(w->data));
      auto *map = (unsigned char *)AgxWin32AsahiTryMap(&native, bo); for (size_t k = 0; k < bytes; ++k) { CHECK(!map[at + k]); map[at + k] = 1; }
      w->used = at + bytes; packs.push_back(bo); programs.push_back(bo); }
    ++b.Gpuva.Submissions; for (auto *p : packs) ((windows_bo *)p)->submitted = true;
    while (programs.size() > 40) { agx_bo_unreference(&native, programs.front()); programs.erase(programs.begin()); }
    unlock(); }
  unsigned count() { lock(); const unsigned n = b.CodeSpareCount; LeaveCriticalSection(&owner.Lock); return n; }
  unsigned stat(int i) { lock(); const unsigned n = b.CodeSpareStats[i]; LeaveCriticalSection(&owner.Lock); return n; }
  void full(unsigned n) { for (int i = 0; count() != n; ++i) { CHECK(i < 20000); std::this_thread::sleep_for(std::chrono::microseconds(250)); } }
  void end() { owner_spares_stop(&owner); gone(); after(); }
  static void gone() { for (int i = 0; threads; ++i) { CHECK(i < 20000); std::this_thread::sleep_for(std::chrono::microseconds(250)); } CHECK(!modules && !heap && !objects); }
  void after() { CHECK(!owner.CreatesOutside && !owner.SpareThread && !owner.SpareWake);
    for (auto *p : programs) agx_bo_unreference(&native, p); if (b.ShaderPack) agx_bo_unreference(&native, b.ShaderPack);
    code_spares_drop(&b); CHECK(!live && !b.LiveBos && !b.CodeSpareCount); }
};
static void until(std::atomic<int> &v, int n) { for (int i = 0; v != n; ++i) { CHECK(i < 20000); std::this_thread::sleep_for(std::chrono::microseconds(250)); } }
static void frames() {
  Device d("8"); d.full(8); unsigned packs = 1;
  /* the last receipt is out: from here on only the end of an execution wakes the thread */
  now += 2000000000; std::this_thread::sleep_for(std::chrono::milliseconds(1300)); d.execute(1); d.full(8);
  for (unsigned f = 0; f < 300; ++f) { now += 2000000000; const unsigned n = f * 7 % 25; d.execute(n); packs += (n + 9) / 10; if (f % 16 == 0) d.full(8); }
  d.full(8); const unsigned taken = d.stat(AgxWin32CodeSpareTaken), missed = d.stat(AgxWin32CodeSpareMissed);
  CHECK(taken > 30 && taken + missed == packs && d.stat(AgxWin32CodeSpareRefilled) == taken + 8);
  now += 2000000000; d.end(); CHECK(told[0] == taken && told[1] == missed && told[2] == taken + 8 && !told[3] && !told[4] && told[5] == 8 && told[6] == 8); }
static void lock_is_free() {
  for (int step = 1; step <= 3; ++step) { Device d("2"); d.full(2); gate = step; d.execute(25); until(inside, step); /* takes two, misses one */
    d.execute(25); d.execute(1); CHECK(inside == step && !d.count() && d.stat(AgxWin32CodeSpareMissed) == 5); gate = 0; d.full(2); d.end(); } }
static void refusal() {
  Device d("4"); d.full(4); gate = 3; d.execute(1); until(inside, 3); d.lock(); CHECK(d.b.CodeSpareCount == 3 && create_reclaim(&d.b) == 3 && !d.b.CodeSpareCount); d.unlock();
  const int woken = wakes; gate = 0; for (int i = 0; i < 50; ++i) { d.execute(1); std::this_thread::sleep_for(std::chrono::microseconds(200)); }
  CHECK(wakes == woken && !d.count() && d.stat(AgxWin32CodeSpareRefilled) == 4 && calls == 5 && d.stat(AgxWin32CodeSpareDropped) == 3);
  now += 6000000000; d.execute(1); d.full(4); d.end(); }
static void refused_spare() {
  Device d("4"); d.full(4); const int before = calls; refuse = 1; d.execute(1);
  for (int i = 0; !d.stat(AgxWin32CodeSpareRefused); ++i) { CHECK(i < 20000); std::this_thread::sleep_for(std::chrono::microseconds(250)); }
  for (int i = 0; i < 30; ++i) { d.execute(1); std::this_thread::sleep_for(std::chrono::microseconds(500)); }
  CHECK(calls == before + 1 && !d.b.Failed && d.stat(AgxWin32CodeSpareTaken) == 4 && d.stat(AgxWin32CodeSpareMissed) == 27);
  refuse = 0; now += 6000000000; d.execute(1); d.full(4); d.end(); }
static void end_in_the_kernel() {
  for (int step = 1; step <= 3; ++step) { Device *d = new Device("8"); d->full(8); gate = step; d->execute(1); until(inside, step);
    std::thread open([] { std::this_thread::sleep_for(std::chrono::milliseconds(20)); gate = 0; }); d->end(); CHECK(!inside); open.join(); delete d; } }
static void in_dllmain() {
  const auto in_time = [](Device &d) { std::atomic<bool> ended{false}; std::thread dog([&] { for (int i = 0; i < 20000 && !ended; ++i) std::this_thread::sleep_for(std::chrono::microseconds(250)); CHECK(ended); });
    owner_spares_stop(&d.owner); ended = true; dog.join(); };
  { loader.lock(); Device d("4"); CHECK(threads == 1 && modules == 1); in_time(d); CHECK(!calls && threads == 1 && modules == 1); d.after(); /* never began */
    loader.unlock(); Device::gone(); CHECK(!calls); }
  { Device d("4"); d.full(4); loader.lock(); in_time(d); CHECK(threads == 1 && modules == 1); d.after(); loader.unlock(); Device::gone(); } /* cannot exit */
  { static std::atomic<int> ran; loader.lock(); auto *w = AgxD3d12WorkerStart([](void *) { ++ran; }, nullptr); CHECK(w && AgxD3d12WorkerStop(w)); /* the work is cancelled */
    loader.unlock(); Device::gone(); CHECK(!ran); }
  { kill_threads = 1; Device d("4"); for (int i = 0; threads; ++i) { CHECK(i < 20000); std::this_thread::yield(); } /* process exit */
    d.owner.SpareThread->State = AgxD3d12Worker::kRunning; in_time(d); kill_threads = 0; } }
static void busy_gpu() {
  Device d("4"); d.full(4); int made = calls; busy = 1; d.execute(1); const auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(60)); };
  /* the receipt is out and nobody executes: only the thread itself looks again */
  now += 2000000000; std::this_thread::sleep_for(std::chrono::milliseconds(1300)); CHECK(calls == made && d.count() == 3); busy = 0; d.full(4);
  gate = 3; d.execute(1); until(inside, 3); busy = 1; made = calls; int proven = proofs; gate = 0; pause(); /* a job came during the lock call */
  CHECK(d.count() == 3 && !d.stat(AgxWin32CodeSpareRefused) && proofs == proven && live == 6 && calls == made);
  busy = 0; d.full(4); CHECK(calls == made && proofs == proven + 1); /* the same buffer, not another one */
  gate = 3; d.execute(1); until(inside, 3); busy = 1; gate = 0; pause(); d.lock(); CHECK(d.b.CodeSpareUnmapped && create_reclaim(&d.b) == 4 && !d.b.CodeSpareUnmapped); d.unlock();
  busy = 0; now += 6000000000; d.execute(1); d.full(4); gate = 3; d.execute(1); until(inside, 3); busy = 1; gate = 0; pause(); d.end(); }
static void the_switch() {
  static const struct { const char *text; unsigned n; } rows[] = {{nullptr, 0}, {"", 0}, {"0", 0}, {"-1", 0}, {"x", 0}, {"8x", 0}, {"9999", 0}, {"1", 1}, {"8", 8}, {"999", 16}};
  for (auto &r : rows) { Device d(r.text); CHECK(d.b.CodeSpareWanted == r.n && !!d.owner.SpareThread == !!r.n); if (r.n) d.full(r.n);
    const int was = lines; d.execute(3); if (!r.n) CHECK(!calls && !d.stat(AgxWin32CodeSpareMissed) && was == lines && !objects); d.end(); } }
int main(int, char **argv) { void (*cases[])() = {frames, lock_is_free, refusal, refused_spare, end_in_the_kernel, the_switch, busy_gpu, in_dllmain};
  at_case = atoi(argv[1]); cases[at_case - 1](); puts("PASS"); }
'''


class CodeSpares(unittest.TestCase):
    CASES = 8

    def build(self, tmp, sanitizer, mutate=None):
        bo = (WINSYS / 'agx_win32_asahi_bo.c').read_text()
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        header = (WINSYS / 'agx_win32_asahi_bo.h').read_text()
        winsys = '\n'.join(body(bo, n) for n in ('code_spares_drop', 'create_reclaim', 'shader_pack_enabled',
                                                 'AgxWin32AsahiCodeSpareFill', 'code_spare_take', 'AgxWin32AsahiShaderCode'))
        parts = {'HEADER': header[header.index('#define AGX_WIN32_CODE_SPARES_MAX'):header.index('struct agx_device;')],
                 'WINSYS': winsys.replace('AGX_BO_EXEC|AGX_BO_LOW_VA,label', '(enum agx_bo_flags)(AGX_BO_EXEC|AGX_BO_LOW_VA),label'),
                 'WORKER': (WINSYS.parent.parent / 'd3d12/agx_d3d12_worker.h').read_text().replace('#pragma once', ''),
                 'OWNER': owner[owner.index('static thread_local AGX_D3D12_OWNER *t_compile_outside;'):owner.index('/* SPARES end */')]}
        if mutate:
            name, old, new = mutate
            self.assertEqual(parts[name].count(old), 1, old)
            parts[name] = parts[name].replace(old, new)
        program = PROGRAM
        for name, value in parts.items():
            program = program.replace('@@' + name + '@@', value)
        (tmp / 'spares.cpp').write_text(program)
        built = subprocess.run(['clang++', '-std=c++17', '-g', '-O1', '-w', '-fsanitize=' + sanitizer, '-I', str(WINSYS),
                                str(tmp / 'spares.cpp'), '-o', str(tmp / 'spares')], capture_output=True, text=True)
        self.assertEqual(built.returncode, 0, built.stderr[:6000])
        return tmp / 'spares'

    def run_case(self, exe, number):
        # Case 5 without its wait frees the device under a running thread, and the
        # sanitizer can then spin with its signals held back: the CPU limit does
        # not end it (three such runs stood 7 to 11 minutes on 2026-12-26).
        try:
            return bounded_run([str(exe), str(number)], 60, capture_output=True, text=True, timeout=25)
        except subprocess.TimeoutExpired:
            return subprocess.CompletedProcess([], -9, '', 'case %d line 0: did not end' % number)

    def test_each_case_with_real_threads(self):
        for sanitizer in ('thread', 'address,undefined'):
            with tempfile.TemporaryDirectory() as tmp:
                exe = self.build(Path(tmp), sanitizer)
                for number in range(1, self.CASES + 1):
                    with self.subTest(sanitizer=sanitizer, case=number):
                        run = self.run_case(exe, number)
                        self.assertEqual((run.returncode, run.stdout), (0, 'PASS\n'), run.stderr[:4000])

    def test_each_case_can_fail(self):
        for number, mutation in (
                (1, ('WINSYS', 'struct agx_bo *spare=b->CodeSpares[--b->CodeSpareCount];\n  ++b->CodeSpareStats[AgxWin32CodeSpareTaken]',
                     'struct agx_bo *spare=b->CodeSpares[b->CodeSpareCount-1];\n  ++b->CodeSpareStats[AgxWin32CodeSpareTaken]')),
                (1, ('WINSYS', 'b->ShaderPackSubmissions!=b->Gpuva.Submissions ||', '')),
                (1, ('OWNER', '  if (wake) SetEvent(wake);\n', '')),
                (2, ('OWNER', 'if (t_wait_outside && leave >= 0) owner_create_outside(leave);', '')),
                (3, ('WINSYS', '  if(mapped && !b->Failed && os_time_get_nano()>=b->CodeSpareUntil) {', '  if(mapped && !b->Failed) {')),
                (3, ('WINSYS', '  unsigned released=code_spares_drop(b);\n', '  unsigned released=0;\n')),
                (3, ('OWNER', ' &&\n      os_time_get_nano() >= owner->Backend.CodeSpareUntil', '')),
                (4, ('WINSYS', '    ++b->CodeSpareStats[AgxWin32CodeSpareRefused];\n    b->CodeSpareUntil=os_time_get_nano()+AGX_WIN32_CODE_SPARE_PAUSE_NS;\n',
                     '    ++b->CodeSpareStats[AgxWin32CodeSpareRefused];\n')),
                (5, ('OWNER', '    (void)AgxD3d12WorkerStop(owner->SpareThread);\n', '')),
                (8, ('WORKER', '{worker->Done, worker->Thread}', '{worker->Thread, worker->Thread}')),
                (8, ('WORKER', '{worker->Done, worker->Thread}', '{worker->Done, worker->Done}')),
                (8, ('WORKER', 'AgxD3d12Worker::kCancelled, AgxD3d12Worker::kCreated) !=', 'AgxD3d12Worker::kCreated, AgxD3d12Worker::kCreated) !=')),
                (7, ('WINSYS', '  if(!b->CodeSpareIdle(b->CodeSpareContext)) return -1;\n', '')),
                (7, ('WINSYS', '    b->CodeSpareUnmapped=spare;\n    return -1;\n', '')),
                (7, ('OWNER', 'more ? 10u : ', '')),
                (6, ('OWNER', "    if (*c < '0' || *c > '9') return;\n", ''))):
            with self.subTest(case=number, mutation=mutation[1][:60]), tempfile.TemporaryDirectory() as tmp:
                run = self.run_case(self.build(Path(tmp), 'thread', mutation), number)
                self.assertNotEqual(run.returncode, 0)
                self.assertRegex(run.stderr, 'case %d line|ThreadSanitizer' % number)

    def test_the_screen_is_closed_without_spares(self):
        text = body((WINSYS / 'agx_win32_asahi_bo.c').read_text(), 'AgxWin32AsahiDetach')
        self.assertLess(text.index('code_spares_drop(b)'), text.index('AgxWin32AsahiCollect(b)'))


if __name__ == '__main__':
    unittest.main()
