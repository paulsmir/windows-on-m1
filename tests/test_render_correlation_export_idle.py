"""The export worker's idle event and its work item agree.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A driver stop waits for the idle event and then frees the work item. The
worker gave up its claim first and set the event later: a receipt asked for in
between cleared the event and queued the item again, and then the old worker's
late set told the stop that all was idle. The stop freed a queued work item.

INVARIANT: a stop never frees a queued item, nothing is queued after it, a
worker that ends leaves the event set exactly when no item is queued, and no
request is lost.

The real worker, queue function and stop run. Another CPU asks for one export
at every step of each of them in turn (at a taken lock it waits for the
release, like a spin lock). Modeled: WDK services and the registry write.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_g4_tdr_drill_poisoned_completion import RENDER, extract

SHIM = r'''
#include <assert.h>
#include <stdint.h>
#include <string.h>
typedef int NTSTATUS, BOOLEAN; typedef unsigned ULONG; typedef long LONG;
typedef int KIRQL, KSPIN_LOCK; typedef void VOID, *PVOID, *PDEVICE_OBJECT;
#define TRUE 1
#define FALSE 0
#define _Use_decl_annotations_
#define NT_SUCCESS(s) ((s) >= 0)
#define STATUS_SUCCESS 0
#define STATUS_PENDING 0x103
#define STATUS_INVALID_PARAMETER (-1)
#define UNREFERENCED_PARAMETER(x) ((void)(x))
#define IO_NO_INCREMENT 0
#define DelayedWorkQueue 0
#define Executive 0
#define KernelMode 0
typedef struct { int Set; } KEVENT;
typedef void (*ROUTINE)(PDEVICE_OBJECT, PVOID);
typedef struct { int Queued, Freed; ROUTINE Routine; PVOID Context; } ITEM, *PIO_WORKITEM;
typedef struct { unsigned ExportAttempted, ExportStatus, Durable, CapturedGeneration, Data; }
    ADMISSION_RENDER_CORRELATION_STATE;
typedef struct {
  KSPIN_LOCK RenderCorrelationLock; ADMISSION_RENDER_CORRELATION_STATE RenderCorrelation;
  PIO_WORKITEM RenderCorrelationWorkItem; KEVENT RenderCorrelationIdle;
  volatile LONG RenderCorrelationDirty, RenderCorrelationWorkerQueued, RenderCorrelationStopping;
} ADMISSION_CONTEXT;
static void AdmissionRenderCorrelationQueueExport(ADMISSION_CONTEXT *Context);
static ADMISSION_CONTEXT a; static ITEM item;
static NTSTATUS AdmissionRenderCorrelationStopWindows(ADMISSION_CONTEXT *Context);
static int stop_instead, steps, ask_at, asked, asking, armed; static unsigned written;

/* One step of the CPU under test: the other CPU may run before it. */
static void step(void) {
  if (!armed || asking) return;
  if (!a.RenderCorrelationLock) {
    if (!asked && steps >= ask_at) {
      asked = asking = 1; a.RenderCorrelation.Data = 2u;
      if (stop_instead) (void)AdmissionRenderCorrelationStopWindows(&a);
      else AdmissionRenderCorrelationQueueExport(&a);
      asking = 0;
    }
  }
  ++steps;
}
static LONG InterlockedExchange(volatile LONG *p, LONG v) { LONG o; step(); o = *p; *p = v; return o; }
static LONG InterlockedCompareExchange(volatile LONG *p, LONG v, LONG c) {
  LONG o; step(); o = *p; if (o == c) *p = v; return o; }
static void KeMemoryBarrier(void) { step(); }
static void KeAcquireSpinLock(KSPIN_LOCK *l, KIRQL *i) { step(); assert(!*l); *i = 0; *l = 1; }
static void KeReleaseSpinLock(KSPIN_LOCK *l, KIRQL i) { (void)i; assert(*l); *l = 0; step(); }
static void KeSetEvent(KEVENT *e, int n, int w) { (void)n; assert(!w); step(); e->Set = 1; }
static void KeClearEvent(KEVENT *e) { step(); e->Set = 0; }
static void IoQueueWorkItem(PIO_WORKITEM w, ROUTINE r, int q, PVOID c) {
  (void)q; step(); assert(!w->Freed && !w->Queued); w->Queued = 1; w->Routine = r; w->Context = c; }
static void IoFreeWorkItem(PIO_WORKITEM w) {
  step(); assert(!w->Queued); w->Freed = 1; step(); }
static void run_item(void) {
  assert(item.Queued && !item.Freed); item.Queued = 0;
  item.Routine(0, item.Context); }
static NTSTATUS KeWaitForSingleObject(KEVENT *e, int a1, int b, int c, void *t) {
  (void)a1; (void)b; (void)c; (void)t; step();
  while (!e->Set) run_item();
  return 0; }
static NTSTATUS AdmissionRenderCorrelationExportSnapshot(ADMISSION_CONTEXT *c,
    const ADMISSION_RENDER_CORRELATION_STATE *s) { (void)c; step(); written = s->Data; return 0; }
static int AdmissionRenderCorrelationMarkExport(ADMISSION_RENDER_CORRELATION_STATE *s,
    unsigned g, ULONG status, unsigned durable) {
  (void)g; s->ExportStatus = status; s->Durable = durable; return 1; }
'''

CASES = r'''
static void setup(int k) {
  memset(&a, 0, sizeof(a)); memset(&item, 0, sizeof(item));
  a.RenderCorrelationWorkItem = &item; a.RenderCorrelationIdle.Set = 1;
  steps = asked = asking = armed = 0; written = 0u; ask_at = k; a.RenderCorrelation.Data = 1u;
}
int main(void) {
  int k, worker_steps = 0, stop_steps = 0;
  /* A stop, with the worker it waits for. */
  for (k = 0; k < 128; ++k) {
    setup(k); armed = 1;
    assert(AdmissionRenderCorrelationStopWindows(&a) == STATUS_SUCCESS);
    if (asked) stop_steps = k;
    assert(item.Freed && !item.Queued && !a.RenderCorrelationWorkItem);
    AdmissionRenderCorrelationQueueExport(&a); /* After the stop: nothing. */
    assert(!item.Queued);
  }
  /* The worker alone, and what it leaves behind. */
  for (k = 0; k < 64; ++k) {
    setup(k); AdmissionRenderCorrelationQueueExport(&a); armed = 1; run_item();
    if (asked) worker_steps = k;
    armed = 0;
    assert(!a.RenderCorrelationLock && a.RenderCorrelationIdle.Set == !item.Queued);
    if (item.Queued) run_item();
    assert(a.RenderCorrelationIdle.Set && !item.Queued && written == (asked ? 2u : 1u));
  }
  /* The stop is the other CPU, while a request is on its way in. */
  for (k = 0; k < 16; ++k) {
    setup(k); armed = stop_instead = 1; AdmissionRenderCorrelationQueueExport(&a);
    assert(asked || k); assert(!asked || (item.Freed && !item.Queued)); stop_instead = 0;
  }
  assert(worker_steps > 5 && worker_steps < 63 && stop_steps > worker_steps && stop_steps < 127);
  return 0;
}
'''


class RenderCorrelationExportIdle(unittest.TestCase):
    def test_no_stop_frees_a_queued_item(self):
        source = (RENDER / 'src/render_call_correlation_windows.c').read_text()
        program = '\n'.join([SHIM] + [extract(source, n) for n in (
            'AdmissionRenderCorrelationExportWorker', 'AdmissionRenderCorrelationQueueExport',
            'AdmissionRenderCorrelationStopWindows')] + [CASES])
        with tempfile.TemporaryDirectory(prefix='export-idle-') as tmp:
            path, binary = Path(tmp) / 'idle.c', Path(tmp) / 'idle'
            path.write_text(program)
            subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-label', '-Wno-unused-function', '-fsanitize=address,undefined', str(path),
                            '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
