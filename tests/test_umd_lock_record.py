"""The record of a pfnLockCb and the table of what the other threads do.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a record that is not complete before the call enters the kernel (EXP3331: a
  Lock stood 76.5 s, and a dump taken then must say for which buffer);
- a call that has not returned overwritten by later calls;
- a thread that holds something in the kernel missing from the record, one that
  ended or returned still named, or a nested site that frees the outer one;
- a line for a short call, or a long one without its line;
- a new pfnLockCb or pfnLock2Cb without a record.
The driver's own functions run, with real threads.
"""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

import umd_slot_mock  # umd_slot_array.h is on the include path
from test_umd_defer_map_wait import GPUVA, ROOT, UMD
from test_umd_deallocated_slot_no_evict import function

RUNTIME = (UMD / 'umd_runtime_device.c').read_text()
SCREEN = (UMD / 'umd_win32_screen.c').read_text()
WAIT = ROOT / 'drivers/apple-agx/mesa/winsys'

PROGRAM = r'''
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <thread>
#include <vector>
#include "umd_wait_profile.h"
#define __declspec(x) thread_local
#define DECLSPEC_ALIGN(n) __attribute__((aligned(n)))
typedef long LONG, HRESULT; typedef long long LONGLONG, LONG64; typedef unsigned UINT; typedef int BOOL;
typedef unsigned long long ULONGLONG; typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define S_OK 0
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
struct ADMISSION_UMD_SCREEN_BUFFER { BOOL Resident, Mapped, SystemDirect, Direct, GpuWritten, Borrowed; UINT SubmissionHolds, ClassId;
  uint64_t Token, Bytes, LastUseFence; const void *NativeBo; };
typedef uintptr_t ULONG_PTR; struct CRITICAL_SECTION { void *OwningThread; };
struct ADMISSION_UMD_DEVICE { uint64_t NextRenderFence; volatile uint64_t *RenderFenceAddress; volatile LONG64 RenderCompletedFence,
  PagingDeferPending, PagingDeferDone; const CRITICAL_SECTION *OwnerLock; };
static std::atomic<LONGLONG> now{24}; static std::atomic<ULONGLONG> tick{0xfffffff0ull}; /* the low 32 bits wrap in this test */
static bool measure; static unsigned clocks;
static BOOL AdmissionUmdMeasureEnabled() { return measure; }
static BOOL QueryPerformanceCounter(LARGE_INTEGER *q) { ++clocks; q->QuadPart = now; return 1; }
static BOOL QueryPerformanceFrequency(LARGE_INTEGER *q) { q->QuadPart = 24000000; return 1; }
static ULONGLONG GetTickCount64() { return tick; }
static std::atomic<unsigned> next_thread{4000}; static thread_local unsigned thread_id;
static unsigned GetCurrentThreadId() { if (!thread_id) thread_id = next_thread += 4; return thread_id; }
static LONG InterlockedIncrement(volatile LONG *v) { return __sync_add_and_fetch(v, 1); }
static LONG InterlockedExchange(volatile LONG *v, LONG n) { return __atomic_exchange_n(v, n, __ATOMIC_SEQ_CST); }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG n, LONG c) { return __sync_val_compare_and_swap(v, c, n); }
struct Row { std::string stage; long hr; std::vector<UINT> v; }; static std::vector<Row> rows;
static void AdmissionUmdDiagnostic(const char *s, HRESULT hr, const UINT *v, UINT n) { assert(n <= 32); rows.push_back({s, hr, {v, v + n}}); }
@@RUNTIME@@
@@FUNCS@@
struct Stand { /* a thread that stands at its sites until the end */
  std::atomic<int> state{0}; unsigned id = 0; std::thread t;
  explicit Stand(std::vector<unsigned> sites) : t([this, sites] { std::vector<unsigned> tokens; id = GetCurrentThreadId();
    for (unsigned s : sites) { if (s < 64) tokens.push_back(AdmissionUmdWaitBegin(s)); else AdmissionUmdKernelEnter(s); }
    state = 1; while (state == 1) std::this_thread::yield();
    for (size_t i = sites.size(); i--;) { if (sites[i] < 64) { AdmissionUmdWaitEnd(tokens.back()); tokens.pop_back(); } else AdmissionUmdKernelLeave(); } }) {
    while (!state) std::this_thread::yield(); }
  ~Stand() { state = 2; t.join(); }
};
static unsigned used() { unsigned n = 0; for (auto &e : AgxUmdKernelThreads.Entry) n += e.Thread != 0; return n; }
int main() {
  volatile uint64_t gpu = 39; CRITICAL_SECTION owner = {(void *)(uintptr_t)4242}; ADMISSION_UMD_DEVICE d = {41, &gpu, 7, 12, 11, &owner}; int bo;
  ADMISSION_UMD_SCREEN_BUFFER s = {1, 0, 1, 0, 0, 0, 1, 3, 0x1234, 65536, 40, &bo};
  static_assert(sizeof(AgxUmdKernelThread) == (sizeof(long) == 4 ? 64 : 72), "one line in Windows");
  static_assert(__alignof__(AgxUmdKernelThreads) == 64 && offsetof(struct AgxUmdKernelThreads, Entry) == 64, "each entry in its own line");
  {
    Stand held({AgxWaitOwnerLock, AgxUmdKernelDeallocate}); tick += 500; Stand young({AgxWaitSubmit}); tick += 20;
    AgxUmdLockRecord r; memset((void *)&r, 0xcc, sizeof(r)); const unsigned site = AdmissionUmdWaitBegin(AgxWaitLock), before = clocks;
    AdmissionUmdLockBegin(&r, &d, &s, AgxWaitLock, 0x4000abc0, 16);
    assert(clocks == before + 1);
    /* this is the moment a dump is taken: both copies are complete */
    const AgxUmdLockRecord &g = AgxUmdLockRecords[r.Entry];
    for (const AgxUmdLockRecord *c : {(const AgxUmdLockRecord *)&r, &g}) {
      assert(!memcmp(&c->Magic, "AGXLOCK1", 8) && c->State == AgxUmdLockInKernel && c->Thread == GetCurrentThreadId() && c->Site == AgxWaitLock);
      assert(c->Allocation == 0x4000abc0 && c->LockFlags == 16 && c->Token == 0x1234 && c->Bytes == 65536 && c->ClassId == 3);
      assert(c->Buffer == (AgxUmdLockResident | AgxUmdLockSystemDirect | AgxUmdLockSubmitted | AgxUmdLockComplete));
      assert(c->LastUse == 40 && c->Submitted == 41 && c->Completed == 39 && c->PagingPending == 12 && c->PagingDone == 11 && c->Start == now && c->Holder == 4242);
      assert(c->OtherCount == 2 && c->Others[0].Thread == held.id && c->Others[0].Ms == 520 && c->Others[1].Thread == young.id && c->Others[1].Ms == 20);
      for (unsigned i = 2; i < AGX_UMD_LOCK_OTHERS; ++i) assert(!c->Others[i].Thread && !c->Others[i].Site && !c->Others[i].Ms); /* no old stack words */
      assert(c->Others[0].Site == (AgxUmdKernelDeallocate | AgxWaitOwnerLock << 16) && c->Others[1].Site == (AgxWaitSubmit | AgxWaitSubmit << 16));
    }
    assert(!memcmp(&AgxUmdKernelThreads.Magic, "AGXTHRD1", 8));
    now += 24000000; gpu = 41; AdmissionUmdLockEnd(&r, &d, S_OK); /* 1 s: no line */
    assert(rows.empty() && g.State == AgxUmdLockReturned && g.Ticks == 24000000);
    AdmissionUmdLockBegin(&r, &d, &s, AgxWaitLock, 5, 16); now += 24000000ll * 76; tick += 76000; gpu = 42; d.NextRenderFence = 43;
    AdmissionUmdLockEnd(&r, &d, -5); AdmissionUmdWaitEnd(site);
    assert(rows.size() == 2 && rows[0].stage == "measure-lock-stall-wait" && rows[1].stage == "measure-lock-stall-end-wait");
    const auto &v = rows[0].v, &e = rows[1].v;
    assert(rows[0].hr == -5 && v[0] == AgxWaitLock && v[1] == 76000000 && v[2] == r.Sequence && v[3] == 5 && v[7] == 0x1234 && v[8] == 64 &&
           v[9] == 40 && v[10] == 41 && v[11] == 41 && v[15] == 2 && v[16] == held.id && v[18] == 520 && v.size() == 32 && v[31] == 4242);
    assert(e[0] == r.Sequence && e[1] == 43 && e[2] == 42 && e[5] == 2 && e[6] == held.id && e[8] == 76520);
    assert(used() == 2); /* this thread is out again */
  }
  assert(!used()); /* ended threads leave nothing */
  /* nested: the outer site stays when the inner one ends; more than the table holds is counted, not written */
  { std::thread([] { for (unsigned i = 0; i < 9; ++i) AdmissionUmdKernelEnter(70 + i); for (unsigned i = 0; i < 8; ++i) AdmissionUmdKernelLeave();
      const auto *e = AdmissionKernelEntry; assert(e && e->Thread == (long)GetCurrentThreadId() && e->Depth == 1 && e->Site[0] == 70);
      AdmissionUmdKernelLeave(); AdmissionUmdKernelLeave(); assert(!AdmissionKernelDepth); }).join(); assert(!used()); }
  { std::vector<std::unique_ptr<Stand>> all; for (int i = 0; i < 40; ++i) all.emplace_back(new Stand({AgxWaitEvict}));
    assert(used() == 32); AgxUmdKernelOther o[3] = {}; assert(AdmissionUmdKernelOthers(o, 2) == 32 && o[1].Thread && !o[2].Thread); }
  assert(!used());
  /* calls that have not returned stay, whatever comes after them */
  AgxUmdLockRecord stuck, other[15], late, again; AdmissionUmdLockBegin(&stuck, &d, &s, AgxWaitLock, 77, 16);
  const AgxUmdLockRecord &kept = AgxUmdLockRecords[stuck.Entry];
  for (unsigned i = 0; i < 100; ++i) { AdmissionUmdLockBegin(&again, &d, &s, AgxWaitLock, 1, 16); assert(again.Entry != stuck.Entry); AdmissionUmdLockEnd(&again, &d, 0); }
  assert(kept.State == AgxUmdLockInKernel && kept.Allocation == 77);
  for (auto &o : other) AdmissionUmdLockBegin(&o, &d, &s, AgxWaitLock, 2, 16);
  AdmissionUmdLockBegin(&late, &d, &s, AgxWaitLock, 3, 16); assert(late.Entry < 0 && late.State == AgxUmdLockInKernel && kept.Allocation == 77);
  AdmissionUmdLockEnd(&late, &d, 0); AdmissionUmdLockEnd(&stuck, &d, 0); assert(kept.State == AgxUmdLockReturned);
  s.NativeBo = nullptr; d.RenderFenceAddress = nullptr; AdmissionUmdLockBegin(&again, &d, &s, AgxWaitLock, 1, 16); /* in its creation: class and size tell */
  assert(!(again.Buffer & AgxUmdLockComplete) && again.ClassId == 3 && again.Bytes == 65536 && again.Completed == 7);
  assert(rows.size() == 2);
  /* a heap outside our buffers: no device, no slot, nothing left of an earlier record */
  AdmissionUmdLockBegin(&again, nullptr, nullptr, AgxUmdKernelHeapLock, 9, 16);
  assert(again.Allocation == 9 && again.Site == AgxUmdKernelHeapLock && !again.Token && !again.Bytes && !again.Buffer && !again.Holder && !again.Submitted && !again.Completed);
  now += 24000000ll * 2; AdmissionUmdLockEnd(&again, nullptr, 0); assert(rows.size() == 4 && rows[2].v[3] == 9 && rows[3].v[1] == 0);
  return 0; }
'''


class LockRecord(unittest.TestCase):
    def test_a_standing_lock_names_its_buffer_and_the_other_threads(self):
        start = RUNTIME.index('DECLSPEC_ALIGN(64) struct AgxUmdKernelThreads AgxUmdKernelThreads')
        runtime = 'extern "C" {\n' + RUNTIME[start:RUNTIME.index('/* End RC42 wait collector. */')]
        first = GPUVA.index('struct AgxUmdLockRecord AgxUmdLockRecords[')
        funcs = 'struct AgxUmdLockRecord AgxUmdLockRecords[AGX_UMD_LOCK_RECORDS];\n' + '\n'.join(
            function(GPUVA, n) for n in ('qpc_us', 'lock_completed', 'AdmissionUmdLockBegin', 'AdmissionUmdLockEnd'))
        self.assertGreater(first, 0)
        with tempfile.TemporaryDirectory(prefix='lock-record-') as tmp:
            src, exe = Path(tmp) / 'lock.cpp', Path(tmp) / 'lock'
            src.write_text(PROGRAM.replace('@@RUNTIME@@', runtime).replace('@@FUNCS@@', funcs))
            built = subprocess.run(['clang++', '-std=c++17', '-w', '-fsanitize=address,undefined', '-include', 'memory',
                                    '-I', str(UMD.parent / 'include'), '-I', str(WAIT), str(src), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr)

    def test_every_buffer_lock_has_a_record(self):
        calls = 0
        for text in (GPUVA, SCREEN, (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()):
            for call in re.finditer(r'->pfnLock2?Cb\(', text):
                calls += 1
                before, after = text[max(0, call.start() - 500):call.start()], text[call.end():call.end() + 250]
                self.assertIn('AdmissionUmdLockBegin(&record', before)
                self.assertIn('AdmissionUmdLockEnd(&record', after)
        self.assertEqual(calls, 4)  # map, staging copy, heap; pfnLock2Cb has one place


if __name__ == '__main__':
    unittest.main()
