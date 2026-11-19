"""measure-memory-idle: how much of a D3D12 device's GPU footprint is idle.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Diagnostic (class D), zero behaviour change: with APPLE_AGX_D3D12_MEMORY_IDLE
absent nothing is stamped, no clock is read and no row is written; with it set
to exactly 1 a D3D12 device writes at most one 16-word row per 10 s window
from the submission path, built under ScreenBufferLock and emitted after it is
released, whose buckets partition the live canonical bytes
(referenced-in-window + idle >= 10 s + never referenced == live).
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_umd_staging_write_watch import function

ROOT = Path(__file__).resolve().parents[1]
UMD = ROOT / 'drivers/apple-agx/render-admission/umd'
SRC = UMD / 'src'

LAYOUT = r'''
#include "umd_memory_idle.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define MiB (1ull << 20)
static ADMISSION_UMD_MEMORY_IDLE_SLOT slot(unsigned long long mib, int resident,
                                           int held, unsigned long long last) {
  ADMISSION_UMD_MEMORY_IDLE_SLOT s;
  memset(&s, 0, sizeof(s));
  s.Live = 1; s.Resident = resident; s.Held = held; s.Bytes = mib * MiB;
  s.LastUseMs = last;
  return s;
}
int main(void) {
  ADMISSION_UMD_MEMORY_IDLE_STATE st;
  ADMISSION_UMD_MEMORY_IDLE_SLOT s[7];
  unsigned long long t[AdmissionUmdIdleTotals];
  unsigned row[ADMISSION_UMD_MEMORY_IDLE_WORDS], slots = 0, i;
  const unsigned long long now = 100000, w = ADMISSION_UMD_MEMORY_IDLE_WINDOW_MS;
  assert(w == 10000 && ADMISSION_UMD_MEMORY_IDLE_WORDS == 16);
  /* Off: never due, nothing recorded. */
  memset(&st, 0, sizeof(st));
  assert(!AdmissionUmdMemoryIdleDue(&st, 0, 5000) && st.StartMs == 0 && !st.Rows);
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 0) && !AdmissionUmdMemoryIdleDue(0, w, 1));
  /* On: the first call starts the clock; then at most one row per window. */
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 1000));
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 10999));
  assert(AdmissionUmdMemoryIdleDue(&st, w, 11000) && st.Rows == 1);
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 11001));
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 20999));
  assert(!AdmissionUmdMemoryIdleDue(&st, w, 500)); /* clock went back */
  assert(AdmissionUmdMemoryIdleDue(&st, w, 50000) && st.Rows == 2);
  /* Census. */
  memset(t, 0, sizeof(t));
  s[0] = slot(64, 1, 1, 0);            /* held now */
  s[1] = slot(32, 1, 0, now - 500);    /* referenced 0.5 s ago */
  s[2] = slot(16, 1, 0, now - 2000);   /* idle 2 s (within the window) */
  s[3] = slot(8, 0, 0, now - 10000);   /* idle 10 s, evicted */
  s[4] = slot(4, 1, 0, 0);             /* never referenced */
  s[5] = slot(1024, 1, 0, 0); s[5].Live = 0; /* not counted at all */
  s[6] = slot(4096, 1, 0, now - 60000); /* 4 GiB idle 60 s: wide */
  for (i = 0; i < 7; ++i) AdmissionUmdMemoryIdleCount(t, &slots, &s[i], now, w);
  assert(slots == 6);
  assert(t[AdmissionUmdIdleLive] == (64 + 32 + 16 + 8 + 4 + 4096ull) * MiB);
  assert(t[AdmissionUmdIdleResident] == (64 + 32 + 16 + 4 + 4096ull) * MiB);
  assert(t[AdmissionUmdIdleReferenced] == (64 + 32 + 16) * MiB);
  assert(t[AdmissionUmdIdleShort] == (16 + 8 + 4096ull) * MiB);
  assert(t[AdmissionUmdIdleLong] == (8 + 4096ull) * MiB);
  assert(t[AdmissionUmdIdleNever] == 4 * MiB);
  assert(t[AdmissionUmdIdleReferenced] + t[AdmissionUmdIdleLong] +
         t[AdmissionUmdIdleNever] == t[AdmissionUmdIdleLive]);
  AdmissionUmdMemoryIdleRow(row, t, slots, 3, w);
  assert(row[0] == ADMISSION_UMD_MEMORY_IDLE_VERSION && row[0] == 1 && row[1] == 6);
  assert(row[2] == (unsigned)t[0] && row[3] == (unsigned)(t[0] >> 32) && row[3] == 1);
  assert(row[4] == (unsigned)t[1] && row[5] == (unsigned)(t[1] >> 32));
  assert(row[6] == (unsigned)t[2] && row[7] == 0);
  assert(row[8] == (unsigned)t[3] && row[9] == 1);
  assert(row[10] == (unsigned)t[4] && row[11] == 1);
  assert(row[12] == 4 * MiB && row[13] == 0);
  assert(row[14] == 3 && row[15] == 10000);
  puts("measure-memory-idle layout: PASS");
  return 0;
}
'''

HARNESS = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include "umd_memory_idle.h"
typedef unsigned UINT; typedef int BOOL; typedef int HRESULT;
typedef unsigned long long ULONGLONG;
#define S_OK 0
#define TRUE 1
#define FALSE 0
#define ARRAYSIZE(a) (sizeof(a)/sizeof((a)[0]))
#define ADMISSION_UMD_SCREEN_BUFFER_SCAN(d) 4u
struct ADMISSION_UMD_SCREEN_BUFFER {
  BOOL Active; UINT KernelAllocation; ULONGLONG Bytes;
  BOOL Resident, KmtResidencyHeld, CopyHeld; UINT SubmissionHolds;
  ULONGLONG LastUseMs;
};
struct ADMISSION_UMD_DEVICE {
  int ScreenBufferLock; UINT MemoryIdleWindowMs;
  ADMISSION_UMD_MEMORY_IDLE_STATE MemoryIdle;
  ADMISSION_UMD_SCREEN_BUFFER ScreenBuffers[4];
};
static ADMISSION_UMD_DEVICE *current;
static void AcquireSRWLockExclusive(int *p) { assert(!*p); *p = 1; }
static void ReleaseSRWLockExclusive(int *p) { assert(*p == 1); *p = 0; }
static unsigned clock_reads; static uint64_t clock_ms;
static uint64_t GetTickCount64() { ++clock_reads; return clock_ms; }
struct Row { std::string name; std::vector<UINT> v; };
static std::vector<Row> rows;
static void AdmissionUmdDiagnostic(const char *name, HRESULT hr, const UINT *v, size_t n) {
  assert(!current->ScreenBufferLock && hr == S_OK && n == 16);
  rows.push_back({name, std::vector<UINT>(v, v + n)});
}
@@BODY@@
/* The submit() tail: stamp held slots, then the receipt (umd_gpuva_windows.c). */
static void queue(ADMISSION_UMD_DEVICE *device) {
  const uint64_t idleNow = memory_idle_now(device);
  AcquireSRWLockExclusive(&device->ScreenBufferLock);
  for (UINT i = 0; i < ADMISSION_UMD_SCREEN_BUFFER_SCAN(device); ++i) {
    auto *slot = &device->ScreenBuffers[i];
    if (idleNow && slot->CopyHeld) slot->LastUseMs = idleNow;
    if (slot->CopyHeld) slot->CopyHeld = FALSE;
  }
  ReleaseSRWLockExclusive(&device->ScreenBufferLock);
  if (idleNow) memory_idle_receipt(device, idleNow);
}
int main() {
  for (int on = 0; on != 2; ++on) {
    ADMISSION_UMD_DEVICE d = {}; current = &d; rows.clear(); clock_reads = 0;
    d.MemoryIdleWindowMs = on ? (UINT)ADMISSION_UMD_MEMORY_IDLE_WINDOW_MS : 0u;
    d.ScreenBuffers[0] = {TRUE, 1, 64u << 20, TRUE, FALSE, FALSE, 0, 0};
    d.ScreenBuffers[1] = {TRUE, 2, 32u << 20, TRUE, FALSE, FALSE, 0, 0};
    d.ScreenBuffers[2] = {TRUE, 0, 16u << 20, FALSE, FALSE, FALSE, 0, 0}; /* no allocation */
    d.ScreenBuffers[3] = {FALSE, 4, 8u << 20, TRUE, FALSE, FALSE, 0, 0};  /* inactive */
    /* 30 s of submissions every 100 ms; slot 0 in each, slot 1 only at t=1 s. */
    for (clock_ms = 1000; clock_ms <= 31000; clock_ms += 100) {
      d.ScreenBuffers[0].CopyHeld = TRUE;
      if (clock_ms == 1000) d.ScreenBuffers[1].CopyHeld = TRUE;
      queue(&d);
    }
    if (!on) {
      /* Off: no clock read, no stamp, no row, no state. */
      assert(clock_reads == 0 && rows.empty());
      assert(!d.ScreenBuffers[0].LastUseMs && !d.MemoryIdle.StartMs);
      continue;
    }
    assert(clock_reads == 301 && rows.size() == 3); /* t = 11, 21, 31 s */
    for (unsigned r = 0; r < rows.size(); ++r) {
      const auto &v = rows[r].v;
      assert(rows[r].name == "measure-memory-idle");
      assert(v[0] == 1 && v[1] == 2 && v[2] == (96u << 20) && v[3] == 0);
      assert(v[4] == (96u << 20) && v[14] == r + 1 && v[15] == 10000);
      /* Slot 0 referenced now; slot 1 last referenced at t = 1 s. */
      assert(v[6] == (64u << 20) && v[8] == (32u << 20) && v[10] == (32u << 20));
      assert(v[12] == 0);
    }
    assert(d.ScreenBuffers[0].LastUseMs == 31000 && d.ScreenBuffers[1].LastUseMs == 1000);
  }
  puts("measure-memory-idle receipt: PASS");
  return 0;
}
'''


def build_run(source, cxx=False):
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / ('t.cpp' if cxx else 't.c')
        exe = Path(tmp) / 't'
        path.write_text(source)
        compiler = os.environ.get('CXX', 'clang++') if cxx else os.environ.get('CC', 'clang')
        subprocess.run([compiler, '-std=c++17' if cxx else '-std=c11', '-Wall', '-Wextra',
                        '-Werror', '-I', str(UMD / 'include'), str(path), '-o', str(exe)],
                       check=True)
        return subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout


class UmdMemoryIdle(unittest.TestCase):
    def test_layout_census_and_window(self):
        self.assertIn('PASS', build_run(LAYOUT))

    def test_production_receipt_off_and_on(self):
        text = (SRC / 'umd_gpuva_windows.c').read_text()
        body = function(text, 'memory_idle_now') + '\n' + function(text, 'memory_idle_receipt')
        self.assertIn('memory_idle_now(', body)
        self.assertIn('memory_idle_receipt(', body)
        self.assertIn('PASS', build_run(HARNESS.replace('@@BODY@@', body), cxx=True))

    def test_submission_wiring_and_switch(self):
        text = (SRC / 'umd_gpuva_windows.c').read_text()
        submit = function(text, 'submit')
        self.assertTrue(submit)
        stamp = submit.index('const uint64_t idleNow=memory_idle_now(device);')
        loop = submit.index('if(idleNow && slot->CopyHeld) slot->LastUseMs=idleNow;', stamp)
        self.assertLess(loop, submit.index(
            'if(slot->CopyHeld) {slot->CopyHeld=FALSE;slot->LastUseFence=*fence;}', loop))
        release = submit.index('ReleaseSRWLockExclusive(&device->ScreenBufferLock);', loop)
        self.assertLess(release, submit.index('if(idleNow) memory_idle_receipt(device,idleNow);'))
        self.assertEqual(text.count('memory_idle_receipt(device'), 1)
        self.assertEqual(text.count('->LastUseMs='), 1)
        runtime = (SRC / 'umd_runtime_device.c').read_text()
        at = runtime.index('device->BorrowedContext = TRUE;')
        switch = runtime[at:runtime.index('return AdmissionUmdRuntimeDeviceAttach(device);', at)]
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_MEMORY_IDLE", option,', switch)
        self.assertIn("== 1u && option[0] == '1'", switch)
        self.assertIn('MemoryIdleWindowMs = (UINT)ADMISSION_UMD_MEMORY_IDLE_WINDOW_MS', switch)
        self.assertEqual(runtime.count('MemoryIdleWindowMs'), 1)


if __name__ == '__main__':
    unittest.main()
