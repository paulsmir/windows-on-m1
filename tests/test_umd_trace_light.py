"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Trace level 2 (APPLE_AGX_UMD_REFUSALS_ONLY=2) exists to measure a stutter
without the trace causing one: a per-draw receipt must return before any
formatting or clock read, while refusals, failed statuses, present, wait,
frame, shader statistics, device and memory shortage lines (a repair that worked
is no refusal) must not be lost. Absent, 0 and 1
write exactly what they wrote before. The writer itself runs.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
TEXT = (ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_runtime_device.c').read_text()
UMD = (ROOT / 'drivers/apple-agx/render-admission/umd/src/umd.c').read_text()

PROGRAM = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>
typedef int BOOL, HRESULT, INIT_ONCE; typedef unsigned UINT; typedef uint32_t DWORD, ULONG; typedef int32_t LONG; typedef long long LONGLONG;
typedef const char *PCSTR; typedef wchar_t WCHAR; typedef const wchar_t *PCWSTR; typedef void *PVOID, *HANDLE; typedef INIT_ONCE *PINIT_ONCE;
typedef size_t SIZE_T; typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define VOID void
#define TRUE 1
#define FALSE 0
#define CALLBACK
#define MAX_PATH 260
#define MAXDWORD 0xffffffffu
#define INIT_ONCE_STATIC_INIT 0
#define _TRUNCATE ((size_t)-1)
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#define UNREFERENCED_PARAMETER(x) (void)(x)
#define FAILED(x) ((HRESULT)(x) < 0)
#define S_OK 0
static const wchar_t *level; static unsigned formats, clocks, lines; static char last[512];
static DWORD GetEnvironmentVariableW(const wchar_t *n, wchar_t *o, DWORD c) {
  const wchar_t *v = !wcscmp(n, L"APPLE_AGX_UMD_REFUSALS_ONLY") ? level : !wcscmp(n, L"APPLE_AGX_UMD_TRACE_FILE") ? L"t" : NULL;
  if (!v) return 0; if (wcslen(v) >= c) return (DWORD)wcslen(v) + 1; wcscpy(o, v); return (DWORD)wcslen(v); }
static BOOL InitOnceExecuteOnce(INIT_ONCE *o, BOOL (*f)(PINIT_ONCE, PVOID, PVOID *), PVOID a, PVOID *b) { if (!*o) { *o = 1; f(o, a, b); } return TRUE; }
static DWORD GetLastError(void) { return 0; } static void SetLastError(DWORD e) { (void)e; }
static DWORD GetCurrentProcessId(void) { return 1; } static DWORD GetCurrentThreadId(void) { return 2; }
static BOOL QueryPerformanceCounter(LARGE_INTEGER *q) { ++clocks; q->QuadPart = 5; return 1; }
static LONG InterlockedIncrement(volatile LONG *v) { return ++*v; }
static LONG InterlockedExchange(volatile LONG *v, LONG n) { LONG o = *v; *v = n; return o; }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG n, LONG c) { LONG o = *v; if (o == c) *v = n; return o; }
static int _snprintf_s(char *o, size_t n, size_t t, const char *f, ...) { va_list a; (void)t; ++formats; va_start(a, f); int r = vsnprintf(o, n, f, a); va_end(a); return r; }
static DWORD AdmissionUmdTraceSession(void) { return 1; }
static void AdmissionUmdTraceAppend(const char *l, DWORD n, BOOL urgent, LONGLONG q) { (void)urgent; (void)q; ++lines; memcpy(last, l, n); last[n] = 0; }
CODE
static int writes(const char *stage, HRESULT hr) {
  const UINT v[] = {7, 8}; const unsigned was = lines; formats = clocks = 0;
  AdmissionUmdDiagnostic(stage, hr, v, 2);
  if (lines == was) { assert(!formats && !clocks); return 0; }
  assert(!strncmp(last, stage, strlen(stage)) && strstr(last, " 00000007 00000008\n")); return 1; }
int main(int argc, char **argv) {
  const HRESULT bad = (HRESULT)0x80004001; const char *mode = argv[1]; (void)argc;
  level = !strcmp(mode, "absent") ? NULL : !strcmp(mode, "1") ? L"1" : !strcmp(mode, "2") ? L"2" : L"0";
  const int light = level && level[0] == '2', only = level && (level[0] == '1' || light);
  const char *keep[] = {"reject-d3d12-command", "reject-private-escape", "device-create", "runtime-set-error", "measure-d3d12-present",
    "measure-d3d12-prepare-present", "measure-present-destroy", "measure-d3d12-wait", "measure-d3d12-wait-path", "measure-d3d12-queue-wait",
    "measure-frame-arm", "measure-slow-buffer-wait", "measure-d3d12-shader-stats", "measure-d3d12-view-mismatch", "measure-d3d12-clear-rect",
    "measure-d3d12-dropped-call", "measure-d3d12-tag-draw",
    "measure-cpu-pool-rehome", "measure-trim", "measure-make-resident-trimmed", "measure-d3d12-unbound-root", "measure-d3d12-predication", "measure-d3d12-pso-eager",
    "measure-d3d12-pass-store", "measure-d3d12-disk-cache", "measure-d3d12-disk-feature", "measure-d3d12-disk-identity",
    "measure-d3d12-translation"};
  const char *drop[] = {"measure-d3d12-cbv", "measure-d3d12-subresource-info", "measure-d3d12-draw", "measure-umd-submit", "measure-batch-deps",
    "measure-gpu-stages", "measure-d3d12-execute", "measure-d3d12-shader", "measure-d3d12-copy-texture"};
  for (unsigned i = 0; i < ARRAYSIZE(keep); ++i) assert(writes(keep[i], S_OK));
  for (unsigned i = 0; i < ARRAYSIZE(drop); ++i) { assert(writes(drop[i], S_OK) == !light); assert(writes(drop[i], bad)); }
  assert(writes("g4-native-map-va-cb", S_OK) == !only); assert(writes("g4-native-map-va-cb", bad) == (light || !only));
  assert(AdmissionUmdDiagnosticEnabled() == !only && AdmissionUmdMeasureEnabled());
  return 0;
}
'''

LOCK = r'''
#include <assert.h>
#include <string.h>
#include <stdint.h>
typedef int BOOL, SRWLOCK; typedef uint32_t DWORD; typedef int32_t LONG; typedef long long LONGLONG; typedef void *HANDLE; typedef const void *PCWSTR;
typedef union { LONGLONG QuadPart; } LARGE_INTEGER;
#define VOID void
#define SRWLOCK_INIT 0
#define INVALID_HANDLE_VALUE ((HANDLE)-1)
static int written;
static BOOL TryAcquireSRWLockExclusive(SRWLOCK *l) { if (*l) return 0; *l = 1; return 1; }
static void AcquireSRWLockExclusive(SRWLOCK *l) { assert(!*l); *l = 1; } /* its owner is dead: this would never return */
static void ReleaseSRWLockExclusive(SRWLOCK *l) { *l = 0; }
static LONG InterlockedExchange(volatile LONG *v, LONG n) { LONG o = *v; *v = n; return o; }
static LONG InterlockedCompareExchange(volatile LONG *v, LONG n, LONG c) { LONG o = *v; if (o == c) *v = n; return o; }
static BOOL QueryPerformanceFrequency(LARGE_INTEGER *q) { q->QuadPart = 10000000; return 1; }
static DWORD GetLastError(void) { return 0; } static void SetLastError(DWORD e) { (void)e; }
static PCWSTR AdmissionUmdTraceConfig(BOOL *r) { *r = 0; return "t"; }
static HANDLE AdmissionUmdTraceHandle(PCWSTR p) { return (HANDLE)p; }
static BOOL WriteFile(HANDLE h, const void *b, DWORD n, DWORD *w, void *o) { (void)h; (void)b; (void)o; written += (int)(*w = n); return 1; }
static BOOL AdmissionUmdTraceSync;
#define __declspec(x) _Thread_local
#define TRUE 1
#define FALSE 0
typedef const char *PCSTR; typedef int32_t HRESULT; typedef uint32_t UINT;
static void AdmissionUmdDiagnostic(PCSTR s, HRESULT h, const UINT *v, UINT c);
CODE
static void AdmissionUmdDiagnostic(PCSTR s, HRESULT h, const UINT *v, UINT c) { (void)h; (void)v; (void)c; AdmissionUmdTraceAppend(s, 1, 1, 0); }
int main(void) {
  AdmissionUmdTraceAppend("a", 1, 1, 0);
  assert(written == 1);
  AdmissionUmdTraceLock = 1;                /* a thread died inside WriteFile */
  AdmissionUmdDiagnosticNoWait("n", 0, 0, 0); /* a device destroyed before our DllMain */
  assert(written == 1 && !AdmissionUmdTraceNoWait);
  AdmissionUmdDiagnosticDetach();
  AdmissionUmdTraceAppend("b", 1, 1, 0);
  AdmissionUmdDiagnosticFlush();
  assert(written == 1);
  AdmissionUmdTraceLock = 0;                /* the usual exit: the line is written */
  AdmissionUmdTraceAppend("c", 1, 0, 0);
  AdmissionUmdDiagnosticFlush();
  assert(written == 2 && !AdmissionUmdTraceLock);
  return 0;
}
'''

OFFSET = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef uintptr_t ULONG_PTR; typedef unsigned UINT; typedef uint32_t DWORD; typedef void *HMODULE; typedef unsigned short WCHAR; typedef const WCHAR *PCWSTR, *LPCWSTR;
#define MAX_PATH 260
#define GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS 4
#define GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT 2
static DWORD error = 1234;
static DWORD GetLastError(void) { return error; } static void SetLastError(DWORD e) { error = e; }
static int GetModuleHandleExW(DWORD f, LPCWSTR a, HMODULE *m) { (void)f; error = 126; if ((ULONG_PTR)a < 0x1000) return 0; *m = (HMODULE)0x1000; return 1; }
static DWORD GetModuleFileNameW(HMODULE m, WCHAR *p, DWORD n) { static const WCHAR t[] = L"C:\\x\\game.exe"; (void)m; (void)n; error = 0; memcpy(p, t, sizeof(t)); return 13; }
CODE
int main(void) {
  UINT name[2], offset;
  AdmissionUmdModuleOffset(0x1010, name, &offset);
  assert(error == 1234 && offset == 0x10 && !memcmp(name, "game.exe", 8));
  AdmissionUmdModuleOffset(0x10, name, &offset); /* in no module */
  assert(error == 1234 && !name[0] && offset == 0x10);
  return 0;
}
'''


class TraceLight(unittest.TestCase):
    def test_levels(self):
        start = TEXT.index('static INIT_ONCE AdmissionUmdTraceOnce')
        code = TEXT[start:TEXT.index('/* EXP1078 context-switch trace')] + block(TEXT, 'VOID AdmissionUmdDiagnostic(PCSTR Stage')
        with tempfile.TemporaryDirectory(prefix='umd-trace-light-') as tmp:
            src, exe = Path(tmp) / 'a.c', Path(tmp) / 'a'
            src.write_text(PROGRAM.replace('CODE', code, 1))
            built = subprocess.run(['clang', '-fsanitize=address,undefined', str(src), '-o', str(exe)], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-3000:])
            for mode in ('absent', '0', '1', '2'):
                ran = subprocess.run([str(exe), mode], capture_output=True, text=True)
                self.assertEqual(ran.returncode, 0, mode + ran.stderr[-3000:])

    def test_the_exit_line_never_waits_for_a_killed_thread(self):
        """ExitProcess ends the other threads first; one of them may own the trace lock for ever."""
        start = TEXT.index('#define ADMISSION_UMD_TRACE_BUFFER_BYTES')
        code = TEXT[start:TEXT.index('static VOID AdmissionUmdTraceWriteLocked')]
        for name in ('static VOID AdmissionUmdTraceWriteLocked(', 'VOID AdmissionUmdDiagnosticDetach(',
                     'static VOID AdmissionUmdTraceAppend(', 'VOID AdmissionUmdDiagnosticFlush(',
                     'VOID AdmissionUmdDiagnosticNoWait('):
            code += block(TEXT, name) + '\n'
        self.run_c(LOCK.replace('CODE', code, 1))
        main = UMD[UMD.index('if (Reason == DLL_PROCESS_DETACH) {'):]
        self.assertLess(main.index('AdmissionUmdDiagnosticDetach();'), main.index('AdmissionUmdDiagnostic("measure-process-exit"'))

    def test_a_handled_fault_keeps_its_last_error(self):
        self.run_c(OFFSET.replace('CODE', block(UMD, 'static void AdmissionUmdModuleOffset('), 1))

    def run_c(self, text):
        with tempfile.TemporaryDirectory(prefix='umd-trace-exit-') as tmp:
            src, exe = Path(tmp) / 'a.c', Path(tmp) / 'a'
            src.write_text(text)
            built = subprocess.run(['clang', '-fshort-wchar', '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-3000:])
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=20)
            self.assertEqual(ran.returncode, 0, ran.stderr[-3000:])


if __name__ == '__main__':
    unittest.main()
