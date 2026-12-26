"""measure-slow-buffer-wait: which buffer a slow Lock or paging wait was for.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- a wait of the CPU map path that names no buffer (then the receipt cannot say
  what the 5 ms per new buffer belong to);
- a label read from a buffer that is gone, or written past its four words;
- a clock read or a line without a trace, or a line for a short wait;
- a release or a trim that leaves the lock half way, on the thread of the spares;
- a tool that reads the words in another order than the driver writes them.
The driver's own functions run; the tool reads the values they wrote.
"""
import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

import umd_slot_mock  # umd_slot_array.h is on the include path
from test_umd_defer_map_wait import GPUVA, ROOT, UMD
from test_umd_deallocated_slot_no_evict import function

PROGRAM = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "agx_win32_wait.h"
#include "umd_slot_array.h"
typedef int HRESULT, BOOL; typedef unsigned UINT; typedef unsigned char BYTE; typedef int LONG;
typedef unsigned long long ULONGLONG; typedef long long LONGLONG, LONG64; typedef uintptr_t ULONG_PTR;
typedef void *HANDLE; typedef int SRWLOCK; typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define APPLE_AGX_GPUVA_WINSYS 1
#define TRUE 1
#define S_OK 0
#define E_FAIL ((HRESULT)0x80004005u)
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
enum { ADMISSION_UMD_SETTLE_SUBMIT = 1, ADMISSION_UMD_SETTLE_CPU_MAP = 4, ADMISSION_UMD_SETTLE_RESTORE = 8 };
struct ADMISSION_UMD_SCREEN_BUFFER { BOOL Active, Mapped, Transition, SystemDirect; UINT SubmissionHolds, SourceHolds, CopyHeld, ClassId;
  uint64_t Token, Bytes; const void *NativeBo; };
struct ADMISSION_UMD_DEVICE { ADMISSION_UMD_SLOT_ARRAY<ADMISSION_UMD_SCREEN_BUFFER, 16> ScreenBuffers; SRWLOCK ScreenBufferLock; BOOL DrawTerminal, ScreenClosing;
  UINT PagingDefer; volatile LONG64 PagingDeferPending, PagingDeferDone; volatile LONG PagingDeferOpen; HANDLE PagingSyncObject;
  void *PagingFenceAddress; HRESULT GpuvaFailure; const char *(*NativeBoLabel)(const void *); };
static bool measure; static unsigned clocks, lines; static LONGLONG now = 7, step; static int held;
static BOOL AdmissionUmdMeasureEnabled() { return measure; }
static BOOL QueryPerformanceCounter(LARGE_INTEGER *q) { ++clocks; q->QuadPart = now; return 1; }
static BOOL QueryPerformanceFrequency(LARGE_INTEGER *q) { q->QuadPart = 24000000; return 1; }
static void AcquireSRWLockShared(SRWLOCK *) { ++held; } static void ReleaseSRWLockShared(SRWLOCK *) { --held; }
static void AcquireSRWLockExclusive(SRWLOCK *) { ++held; } static void ReleaseSRWLockExclusive(SRWLOCK *) { --held; }
static LONG64 InterlockedCompareExchange64(volatile LONG64 *v, LONG64, LONG64) { return *v; }
static void AdmissionUmdDiagnostic(const char *stage, HRESULT hr, const UINT *v, UINT n) {
  assert(!held && hr == S_OK && n == 10); ++lines; printf("%s status=0 pid=1 tid=2 qpc=3", stage);
  for (UINT i = 0; i < n; ++i) printf(" %08x", v[i]); puts(""); }
static int outside, left; int AdmissionUmdWaitOutside(void *, int leave) { assert(outside == !leave); left += leave; outside = leave; return 1; }
static int wait_object(ADMISSION_UMD_DEVICE *, HANDLE, uint64_t) { now += step; return 1; }
static void paging_defer_reached(ADMISSION_UMD_DEVICE *d, uint64_t f, UINT, bool, LONGLONG) { d->PagingDeferDone = (LONG64)f; }
static void va_record(...) {}
static int wait_paging_at(ADMISSION_UMD_DEVICE *, uint64_t, UINT, uint64_t);
static int restore_residency(ADMISSION_UMD_DEVICE *d, uint64_t t) { return wait_paging_at(d, 9, 6, t); }
struct bo { const char *label; };
static const char *label_of(const void *b) { assert(held); return static_cast<const bo *>(b)->label; }
@@FUNCS@@
int main() {
  static ADMISSION_UMD_DEVICE d; bo shader = {"Linked executable of 32"};
  auto &s = d.ScreenBuffers[2]; s.Active = s.Transition = s.SystemDirect = TRUE; s.Token = 11; s.ClassId = 3; s.Bytes = 65536; s.NativeBo = &shader;
  d.PagingDefer = 1; d.NativeBoLabel = label_of; step = 24000 * 3;
  auto map = [&] { d.PagingDeferPending = d.PagingDeferDone + 1; assert(AdmissionUmdGpuvaRestoreCpuMapResidency(&d, 11)); };
  const unsigned before = clocks; map(); assert(!lines && clocks == before + 4); /* no trace: only the older receipt's clocks */
  measure = true; map(); assert(lines == 2);           /* the pending map of the queue, then its residency */
  step = 23999; map(); assert(lines == 2);             /* below 1 ms */
  assert(left == 6 && !outside);                       /* each wait for a buffer leaves the lock of a spare's thread */
  step = 24000; d.PagingDeferPending += 2; assert(AdmissionUmdGpuvaSettlePaging(&d, ADMISSION_UMD_SETTLE_SUBMIT) && lines == 3);
  assert(left == 6);                                   /* a wait for no buffer is in the middle of a change: never */
  s.NativeBo = NULL; assert(wait_paging_at(&d, 1, 1, 11) && lines == 4);     /* still in its creation */
  s.NativeBo = &shader; d.NativeBoLabel = NULL; assert(wait_paging_at(&d, 1, 1, 11) && lines == 5);
  s.Active = 0; assert(wait_paging_at(&d, 1, 1, 11) && lines == 6);          /* gone */
  assert(!held); return 0; }
'''


class SlowBufferWait(unittest.TestCase):
    def test_each_wait_names_its_buffer(self):
        funcs = '\n'.join(function(GPUVA, n) for n in (
            'qpc_us', 'find_slot', 'AdmissionUmdSlowWaitBegin', 'AdmissionUmdSlowWaitEnd', 'wait_paging_at',
            'settle_paging', 'AdmissionUmdGpuvaSettlePaging', 'AdmissionUmdGpuvaRestoreCpuMapResidency'))
        with tempfile.TemporaryDirectory(prefix='slow-wait-') as tmp:
            src, exe = Path(tmp) / 'slow.cpp', Path(tmp) / 'slow'
            src.write_text(PROGRAM.replace('@@FUNCS@@', funcs))
            built = subprocess.run(['clang++', '-std=c++17', '-w', '-fsanitize=address,undefined', '-I', str(UMD),
                                    '-I', str(UMD.parent / 'include'), '-I', str(ROOT / 'drivers/apple-agx/mesa/winsys'),
                                    str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stderr)
        spec = importlib.util.spec_from_file_location('slow', ROOT / 'tools/agx_slow_buffer_waits.py')
        tool = importlib.util.module_from_spec(spec); spec.loader.exec_module(tool)
        rows = [(r['kind'], r['site'], r['cls'], r['kib'], r['us'], r['token'], r['label'])
                for r in tool.parse(ran.stdout.splitlines())]
        name = 'Linked executabl'
        self.assertEqual(rows, [('paging', 20, 3, 64, 3000, 11, name), ('paging', 6, 3, 64, 3000, 11, name),
                                ('paging', 17, 0, 0, 1000, 0, '-'), ('paging', 1, 3, 64, 1000, 11, '-'),
                                ('paging', 1, 3, 64, 1000, 11, '-'), ('paging', 1, 0, 0, 1000, 11, '-')])
        self.assertEqual(tool.table(tool.parse(ran.stdout.splitlines()))[0], (name, 3, 64, 'paging', 20, 1, 3000, 3000))


if __name__ == '__main__':
    unittest.main()
