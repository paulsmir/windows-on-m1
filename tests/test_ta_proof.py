"""R5 overlap: may a render's geometry (TA) run beside the compute batch submitted directly before it?

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A wrong "yes" lets the vertex stage read memory the compute job is still writing, which corrupts pictures silently.
The proof (agx_d3d12_ta_proof.h) and its owner wiring (agx_d3d12_windows.cpp, the real functions) must refuse every
access that overlaps, is unplaced or is made by a driver launch nobody named; must free the render whose vertex stage
shares nothing with the compute batch even behind a global UAV barrier; and must do nothing with the switch off. Every
rule is planted broken once, and the test must see it.
"""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
D3D12 = ROOT / 'drivers/apple-agx/d3d12'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
PROOF = D3D12 / 'agx_d3d12_ta_proof.h'
OWNER = WINSYS / 'agx_d3d12_windows.cpp'
DDI = D3D12 / 'agx_d3d12_ddi.cpp'
DXBC_C = ROOT / 'drivers/apple-agx/mesa/dxbc/dxbc_to_nir.c'

# no assert(): suites also run with NDEBUG
CHECK = '#include <stdio.h>\n#include <stdlib.h>\n' \
        '#define CHECK(x) do { if (!(x)) { printf("line %d: %s\\n", __LINE__, #x); exit(1); } } while (0)\n'

PROOF_PROGRAM = CHECK + r'''
#include "agx_d3d12_ta_proof.h"
#define V AGX_D3D12_JOB_VERTEX
#define ARGS (V | AGX_D3D12_JOB_SRC_IND_ARGS)
#define A ((const void *)0xA0)
#define B ((const void *)0xB0)
static AGX_D3D12_TA_PROOF p;
static unsigned n; /* the winsys launch counter */
static void dispatch(const void *heap, unsigned long long lo, unsigned long long hi, unsigned flags, unsigned alias) {
  AgxD3d12TaCommandBegin(&p, 2u, n);
  AgxD3d12TaCompute(&p, heap, lo, hi, flags, alias);
  ++n;
  AgxD3d12TaCommandEnd(&p);
}
static void draw(const void *heap, unsigned long long lo, unsigned long long hi, unsigned flags, unsigned alias) {
  AgxD3d12TaCommandBegin(&p, 5u, n);
  AgxD3d12TaDraw(&p, heap, lo, hi, flags, alias);
  AgxD3d12TaCommandEnd(&p);
}
static void begin(void) { AgxD3d12TaBegin(&p, 1u); }
static void c4(void) { begin(); dispatch(A, 100, 200, 1u, 0u); }
static void compute(unsigned driver) { AgxD3d12TaSubmit(&p, 2u, 0u, driver, n, 0u); }
static void render(unsigned only) { AgxD3d12TaSubmit(&p, 1u, 0u, 0u, n, only); }
static unsigned why(unsigned prelude) { return AgxD3d12TaRefusal(&p, prelude, 0, 0); }
static unsigned expand(unsigned driver) { return AgxD3d12TaExpandRefusal(&p, driver); }
static void counted(unsigned long long lo) { AgxD3d12TaCommandBegin(&p, 5u, n); AgxD3d12TaDraw(&p, A, lo, lo + 20, ARGS, 0u); }
int main(void) {
  unsigned i;
  /* not followed: never free */
  AgxD3d12TaBegin(&p, 0u); dispatch(A, 0, 1, 1u, 0u); compute(0u); CHECK(why(0u) == 1u);
  /* bytes: disjoint, adjacent, one shared byte, another heap */
  c4(); draw(A, 200, 300, V, 0u); draw(A, 0, 100, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  c4(); draw(A, 199, 300, V, 0u); compute(0u); CHECK(why(0u) == 10u);
  c4(); draw(A, 0, 101, V, 0u); compute(0u); CHECK(why(0u) == 10u);
  c4(); draw(B, 100, 200, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  /* read / read is no hazard, a vertex-stage write over a compute read is */
  begin(); dispatch(A, 100, 200, 0u, 0u); draw(A, 100, 200, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  begin(); dispatch(A, 100, 200, 0u, 0u); draw(A, 100, 200, V | 1u, 0u); compute(0u); CHECK(why(0u) == 10u);
  /* a read and a write of the same bytes stay two ranges */
  begin(); dispatch(A, 100, 200, 0u, 0u); dispatch(A, 150, 160, 1u, 0u);
  draw(A, 100, 150, V, 0u); draw(A, 160, 200, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  begin(); dispatch(A, 100, 200, 0u, 0u); dispatch(A, 150, 160, 1u, 0u); draw(A, 155, 156, V, 0u); compute(0u);
  CHECK(why(0u) == 10u);
  /* the pixel stage waits in the 3D queue: its accesses need no proof */
  c4(); draw(A, 100, 200, 0u, 0u); compute(0u); CHECK(why(0u) == 0u);
  /* a UAV the shader stores nothing to is a read; the same binding with a store is a write */
  begin(); dispatch(A, 100, 200, 1u | AGX_D3D12_TA_NO_STORE, 0u); draw(A, 100, 200, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  for (i = 0; i < 2u; ++i) {
    begin();
    AgxD3d12TaCommandBegin(&p, 2u, n);
    p.TableNoStore = i;
    AgxD3d12TaComputeTable(&p, A, 100, 200, 1u, 0u);
    ++n;
    AgxD3d12TaCommandEnd(&p);
    dispatch(B, 0, 8, 1u, 0u);
    draw(A, 100, 200, V, 0u); compute(0u); CHECK(why(0u) == (i ? 0u : 10u));
    /* the mark ends with its dispatch */
    AgxD3d12TaCommandBegin(&p, 2u, n);
    CHECK(!p.TableNoStore);
    AgxD3d12TaCommandEnd(&p);
  }
  /* unplaced, on each side; tiled and shared memory */
  c4(); AgxD3d12TaCommandBegin(&p, 5u, n); AgxD3d12TaUnplaced(&p, 0u); AgxD3d12TaCommandEnd(&p); compute(0u); CHECK(why(0u) == 11u);
  c4(); AgxD3d12TaCommandBegin(&p, 2u, n); AgxD3d12TaUnplaced(&p, 1u); ++n; AgxD3d12TaCommandEnd(&p);
  CHECK(p.Compute.Lost && !p.Vertex.Lost); compute(0u); CHECK(why(0u) == 11u);
  c4(); draw(0, 0, 0, V, 0u); compute(0u); CHECK(why(0u) == 11u);
  c4(); draw(B, 8, 8, V, 0u); compute(0u); CHECK(why(0u) == 11u);
  c4(); draw(B, 0, 8, V, AGX_D3D12_TA_HEAP_TILED); compute(0u); CHECK(why(0u) == 11u);
  c4(); draw(B, 0, 8, V, AGX_D3D12_TA_HEAP_SHARED); compute(0u); CHECK(why(0u) == 11u);
  c4(); dispatch(B, 0, 8, 1u, AGX_D3D12_TA_HEAP_TILED); compute(0u); CHECK(why(0u) == 11u);
  c4(); dispatch(B, 0, 8, 1u, AGX_D3D12_TA_HEAP_SHARED); draw(A, 0, 8, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  /* more ranges than the set holds: refused; exactly full: still exact */
  for (i = 0; i < 2u; ++i) {
    unsigned k;
    begin();
    for (k = 0; k < AGX_D3D12_TA_RANGES + i; ++k) dispatch(A, 1000u + 16u * k, 1008u + 16u * k, 1u, 0u);
    draw(A, 0, 8, V, 0u); compute(0u); CHECK(why(0u) == (i ? 11u : 0u));
  }
  /* merging never forgets bytes: growth to either side */
  begin(); dispatch(A, 100, 200, 1u, 0u); dispatch(A, 50, 100, 1u, 0u); dispatch(A, 200, 250, 1u, 0u);
  CHECK(p.Compute.Count == 1u && p.Compute.R[0].Lo == 50u && p.Compute.R[0].Hi == 250u);
  /* a driver launch nobody named; the next batch starts clean */
  c4(); compute(1u); CHECK(why(0u) == 6u); render(1u);
  dispatch(A, 0, 1, 1u, 0u); draw(A, 100, 200, V, 0u); compute(0u); CHECK(why(0u) == 0u);
  /* own prelude, folded expansion */
  c4(); compute(0u); CHECK(why(1u) == 9u && why(AGX_D3D12_JOB_FOLDED) == 13u);
  /* what is directly before: nothing, a render, the compute, the render's own expansion */
  begin(); CHECK(why(0u) == 2u);
  c4(); compute(0u); render(1u); CHECK(why(0u) == 2u);
  c4(); AgxD3d12TaSubmit(&p, 2u, 1u, 1u, n, 0u); CHECK(why(0u) == 14u);
  compute(0u); CHECK(why(0u) == 0u);
  /* ... and the expansion took none of the application's ranges with it */
  c4(); draw(A, 100, 101, V, 0u); AgxD3d12TaSubmit(&p, 2u, 1u, 1u, n, 0u); compute(0u); CHECK(why(0u) == 10u);
  /* vertex ranges: forgotten only when no other render stays open */
  for (i = 0; i < 2u; ++i) {
    c4(); draw(A, 150, 151, V, 0u); compute(0u); render(i); dispatch(A, 100, 200, 1u, 0u); compute(0u);
    CHECK(why(0u) == (i ? 0u : 10u));
  }
  /* flushed inside the next command: an active dispatch counts once it launched */
  for (i = 0; i < 2u; ++i) {
    c4(); draw(B, 0, 8, V, 0u);
    AgxD3d12TaCommandBegin(&p, 2u, n);
    AgxD3d12TaCompute(&p, B, 0, 8, 1u, 0u);
    n += i;
    compute(0u); CHECK(why(0u) == (i ? 10u : 0u));
    AgxD3d12TaCommandEnd(&p);
    /* ... and is in the next batch in both cases */
    compute(0u); CHECK(why(0u) == 10u);
  }
  /* the active draw's own accesses count, under their own reason */
  c4(); AgxD3d12TaCommandBegin(&p, 5u, n); AgxD3d12TaDraw(&p, A, 100, 101, V, 0u); compute(0u); CHECK(why(0u) == 15u);
  c4(); AgxD3d12TaCommandBegin(&p, 5u, n); AgxD3d12TaDraw(&p, 0, 0, 0, V, 0u); compute(0u); CHECK(why(0u) == 11u);

  /* the hoist of the stream expansion over the open compute batch */
  c4(); counted(200); CHECK(expand(0u) == AGX_D3D12_JOB_EB_HOIST); CHECK(expand(1u) == AGX_D3D12_JOB_EB_UNPROVEN);
  c4(); counted(190); CHECK(expand(0u) == AGX_D3D12_JOB_EB_WB_WRITES_INPUT);
  begin(); dispatch(A, 100, 200, 0u, 0u); counted(190); CHECK(expand(0u) == AGX_D3D12_JOB_EB_HOIST);
  c4(); AgxD3d12TaCommandBegin(&p, 5u, n); AgxD3d12TaDraw(&p, A, 100, 200, V | AGX_D3D12_JOB_SRC_VB, 0u);
  CHECK(expand(0u) == AGX_D3D12_JOB_EB_UNPROVEN); /* no expansion input named */
  AgxD3d12TaDraw(&p, B, 0, 20, ARGS, 0u);
  CHECK(expand(0u) == AGX_D3D12_JOB_EB_HOIST); /* the vertex buffer is read by R, behind the compute batch */
  AgxD3d12TaUnplaced(&p, 0u); CHECK(expand(0u) == AGX_D3D12_JOB_EB_UNPROVEN);
  begin(); dispatch(0, 0, 0, 1u, 0u); counted(200); CHECK(expand(0u) == AGX_D3D12_JOB_EB_UNPROVEN);
  c4(); counted(200); AgxD3d12TaCommandEnd(&p); CHECK(expand(0u) == AGX_D3D12_JOB_EB_UNPROVEN);
  AgxD3d12TaBegin(&p, 0u); counted(200); CHECK(expand(0u) == AGX_D3D12_JOB_EB_UNPROVEN);

  /* receipt */
  {
    static AGX_D3D12_TA_COUNTS c;
    AGX_D3D12_TA_RANGE x = {A, 512, 576, 1u}, y = {B, 1ull << 41, (1ull << 41) + (1ull << 33), 0u};
    unsigned v[AGX_D3D12_TA_VALUES];
    CHECK(AGX_D3D12_TA_VALUES <= 32u);
    AgxD3d12TaNote(&c, 0u, 0, 0); AgxD3d12TaNote(&c, 10u, &x, &y);
    AgxD3d12TaValues(&c, 1u, 7u, 9u, v);
    CHECK(v[0] == 1u && v[1] == 1u && v[2] == 7u && v[3] == 9u && v[4] == 0u && v[4 + 10] == 1u);
    CHECK(v[21] == 2u && v[22] == 64u && v[23] == 1u && v[25] == 0xffffffffu && v[26] == 0xffffffffu && v[27] == 0u);
    for (i = 0; i < 20u; ++i) AgxD3d12TaNote(&c, 2u, 0, 0); /* positions past the last are dropped */
    AgxD3d12TaValues(&c, 7u, 0u, 0u, v); CHECK(v[4 + 2] == 1u);
  }
  return 0;
}
'''

# (name, old, new): each must make PROOF_PROGRAM fail
PROOF_MUTANTS = [
    ('unplaced access forgotten', 's->Lost |= AGX_D3D12_TA_LOST_UNPLACED;\n    return;', 'return;'),
    ('full set forgotten', 's->Lost |= AGX_D3D12_TA_LOST_FULL;', ''),
    ('read merged into write', '((r->Flags ^ flags) & 1u) || ', ''),
    ('merge loses the low end', 'if (lo < r->Lo) r->Lo = lo;', ''),
    ('merge loses the high end', 'if (hi > r->Hi) r->Hi = hi;', ''),
    ('last byte', 'p->Lo >= q->Hi || q->Lo >= p->Hi', 'p->Lo + 1u >= q->Hi || q->Lo >= p->Hi'),
    ('first byte', 'p->Lo >= q->Hi || q->Lo >= p->Hi', 'p->Lo >= q->Hi || q->Lo + 1u >= p->Hi'),
    ('adjacent counts', 'p->Lo >= q->Hi || q->Lo >= p->Hi', 'p->Lo > q->Hi || q->Lo > p->Hi'),
    ('heap ignored', 'if (p->Heap != q->Heap || ', 'if ('),
    ('read / read refused', ' || !((p->Flags | q->Flags) & 1u)) continue;', ') continue;'),
    ('vertex write ignored', '!((p->Flags | q->Flags) & 1u)', '!(q->Flags & 1u)'),
    ('follows a nested replay', 'p->Open = followed ? 1u : 0u;', 'p->Open = 1u;'),
    ('pixel stage counted', 'if (!p->Open || !(flags & AGX_D3D12_JOB_VERTEX)) return;', 'if (!p->Open) return;'),
    ('vertex alias', 'if (alias) heap = 0;', ''),
    ('compute alias', 'if (alias & AGX_D3D12_TA_HEAP_TILED) heap = 0;', ''),
    ('store mark ignored', 'if (flags & AGX_D3D12_TA_NO_STORE) flags &= ~1u;', ''),
    ('table mark always on', 'p->TableNoStore ? flags | AGX_D3D12_TA_NO_STORE : flags', 'flags | AGX_D3D12_TA_NO_STORE'),
    ('table mark survives', '  p->Launches = launches;\n  p->TableNoStore = 0u;', '  p->Launches = launches;'),
    ('unplaced on the wrong side', '(dispatch ? &p->ComputeStaged : &p->VertexStaged)', '(dispatch ? &p->VertexStaged : &p->VertexStaged)'),
    ('expansion unseen', 'if (kind == 2u && expansion) {', 'if (0) {'),
    ('active dispatch never counts', 'if (p->Active && launches != p->Launches) ', 'if (0) '),
    ('active dispatch always counts', 'if (p->Active && launches != p->Launches) ', ''),
    ('driver launch ignored', 'if (driver) p->LastCompute.Lost', 'if (0) p->LastCompute.Lost'),
    ('compute set not restarted', '    AgxD3d12TaSetClear(&p->Compute);\n    p->Previous', '    p->Previous'),
    ('open render forgotten', 'if (only) AgxD3d12TaSetClear(&p->Vertex);', 'AgxD3d12TaSetClear(&p->Vertex);'),
    ('vertex set never cleared', 'if (only) AgxD3d12TaSetClear(&p->Vertex);', ''),
    ('render not recorded', '  p->Previous = AGX_D3D12_TA_PREVIOUS_RENDER;\n', ''),
    ('not followed', 'if (!p->Open) return 1u;', ''),
    ('folded', 'if (AgxD3d12JobFoldRefusal(prelude)) return AGX_D3D12_JOB_REFUSAL_FOLDED;', ''),
    ('behind expansion', 'if (p->Previous == AGX_D3D12_TA_PREVIOUS_EXPANSION) return 14u;', ''),
    ('previous kind', 'if (p->Previous != AGX_D3D12_TA_PREVIOUS_COMPUTE) return 2u;', ''),
    ('prelude', 'if (prelude & 1u) return 9u;', ''),
    ('compute lost', 'if (p->LastCompute.Lost || p->Vertex.Lost', 'if (p->Vertex.Lost'),
    ('vertex lost', 'p->LastCompute.Lost || p->Vertex.Lost || ', 'p->LastCompute.Lost || '),
    ('staged vertex lost', ' || p->VertexStaged.Lost) return 11u;', ') return 11u;'),
    ('conflict', 'if (AgxD3d12TaSetConflict(&p->Vertex, &p->LastCompute, x, y)) return 10u;', ''),
    ('staged conflict', 'if (AgxD3d12TaSetConflict(&p->VertexStaged, &p->LastCompute, x, y)) return 15u;', ''),
    ('hoist: driver', '!p->Active || driver || ', '!p->Active || '),
    ('hoist: compute lost', 'driver || p->Compute.Lost || ', 'driver || '),
    ('hoist: vertex lost', 'p->ComputeStaged.Lost ||\n      p->VertexStaged.Lost)', 'p->ComputeStaged.Lost)'),
    ('hoist: input written', 'return AGX_D3D12_JOB_EB_WB_WRITES_INPUT;', 'continue;'),
    ('hoist: reads block', ' && (y->Flags & 1u))\n        return', ')\n        return'),
    ('hoist: no input', 'return any ? AGX_D3D12_JOB_EB_HOIST : AGX_D3D12_JOB_EB_UNPROVEN;', 'return AGX_D3D12_JOB_EB_HOIST;'),
    ('hoist: vertex buffer blocks', 'if (!(x->Flags & inputs)) continue;', ''),
    ('position overrun', 'if (c->Position < AGX_D3D12_TA_POSITIONS) {', 'if (c->Position <= AGX_D3D12_TA_POSITIONS) {'),
]

OWNER_PRELUDE = CHECK + r'''
#include <cstdint>
#include <cstring>
#include <time.h>
typedef int BOOL; typedef unsigned UINT; typedef int HRESULT; typedef unsigned long DWORD; typedef void *PVOID;
#define TRUE 1
#define FALSE 0
#define S_OK 0
#define CALLBACK
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
struct SRWLOCK { int held; };
#define SRWLOCK_INIT {0}
struct INIT_ONCE { int done; }; typedef INIT_ONCE *PINIT_ONCE;
#define INIT_ONCE_STATIC_INIT {0}
/* a recursive or missing lock is a hang or a race on Windows */
static void AcquireSRWLockExclusive(SRWLOCK *l) { CHECK(!l->held); l->held = 1; }
static void ReleaseSRWLockExclusive(SRWLOCK *l) { CHECK(l->held); l->held = 0; }
static void InitOnceExecuteOnce(PINIT_ONCE o, BOOL (*f)(PINIT_ONCE, PVOID, PVOID *), PVOID a, PVOID *b) {
  if (!o->done++) f(o, a, b); }
static unsigned env_before;
static DWORD GetEnvironmentVariableA(const char *name, char *value, DWORD) {
  if (strcmp(name, "APPLE_AGX_D3D12_EXPAND_BEFORE") || !env_before) return 0;
  value[0] = '1'; value[1] = 0; return 1; }
static DWORD thread_id = 1; static DWORD GetCurrentThreadId() { return thread_id; }
static BOOL AdmissionUmdMeasureEnabled() { return TRUE; }
static unsigned rows, before_row[24], after_row[28];
static void AdmissionUmdDiagnostic(const char *tag, HRESULT, const UINT *v, unsigned n) {
  ++rows;
  /* the UMD log refuses a longer row (umd_runtime_device.c) */
  if (strstr(tag, "r6-") || strstr(tag, "ta-proof") || strstr(tag, "expand-before")) CHECK(n <= 32u);
  if (!strcmp(tag, "measure-d3d12-r6-admission") && v[1] == 0u) memcpy(before_row, v, sizeof(before_row));
  if (!strcmp(tag, "measure-d3d12-ta-proof") && v[1] == 0u) memcpy(after_row, v, sizeof(after_row)); }
struct pipe_context { unsigned launches, unexplained, renders; };
struct pipe_resource;
static unsigned AgxWin32AsahiContextLaunches(pipe_context *c) { return c ? c->launches : 0u; }
static unsigned AgxWin32AsahiContextUnexplained(pipe_context *c) { return c ? c->unexplained : ~0u; }
static unsigned AgxWin32AsahiContextOpenRenders(pipe_context *c) { return c->renders; }
static unsigned long long AgxWin32AsahiContextNewestFence(pipe_context *) { return 1; }
static int AgxWin32AsahiContextFaulted(pipe_context *) { return 0; }
static int AgxWin32AsahiFlushComputeBatch(pipe_context *) { return 0; }
static unsigned AgxWin32AsahiResourceBoHandle(pipe_resource *) { return 0; }
struct AGX_D3D12_OWNER { pipe_context *Context; UINT PendingDraws, PendingCopies, PendingDispatches, DeferredResolves;
  bool UploadDeferred; };
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
extern "C" { volatile unsigned AgxWin32Ov2Feature, AgxWin32Ov2CrossFeature, AgxWin32Ov5Feature; }
#define APPLE_AGX_GPUVA_WINSYS 1
#include "agx_d3d12_job_barriers.h"
#include "agx_d3d12_ta_proof.h"
'''

OWNER_PROGRAM = r'''
static pipe_context pipe_;
static AGX_D3D12_OWNER own = {&pipe_, 0, 0, 0, 0, false};
#define V AGX_D3D12_JOB_VERTEX
static const void *const TARGET = (void *)0x1000, *const ARG = (void *)0x2000, *const VERTS = (void *)0x3000;
static unsigned alias_of(const void *h) { return h == (void *)0x4000 ? AGX_D3D12_TA_HEAP_TILED : 0u; }
static void open_execution() {
  AgxD3d12OwnerJobExecution(1u);
  AgxD3d12OwnerJobHeapAlias(alias_of);
  AgxD3d12OwnerJobCrossBegin(&own, (void *)7);
}
static void dispatch(const void *heap, unsigned long long lo, unsigned long long hi, unsigned flags) {
  AgxD3d12OwnerJobCommand(2u); AgxD3d12OwnerJobDispatchRange(heap, lo, hi, flags); ++pipe_.launches; AgxD3d12OwnerJobCommand(0u); }
/* C4 (writes the target; UAV barrier), R5 (counted draw), then C6 flushes them as the winsys does: E, C4, R5 */
struct Frame { const void *vertex; unsigned long long lo; int hoist; unsigned ta; };
enum { PLAIN, RESOLVE, DRIVER, UNPLACED, THREAD, NESTED, PENDING };
static Frame frame(const void *vertex, unsigned long long lo, int mode = PLAIN) {
  Frame f = {vertex, lo, 0, 0};
  own.PendingCopies = mode == PENDING;
  open_execution();
  own.PendingCopies = 0;
  if (mode == NESTED) AgxD3d12OwnerJobCrossBegin(&own, (void *)7);
  dispatch(TARGET, 0, 4096, 1u | AGX_D3D12_JOB_SRC_VIEW);
  if (mode == RESOLVE) { AgxD3d12OwnerJobCommand(9u); AgxD3d12OwnerJobResolveWrite(ARG, 64, 72); ++pipe_.launches; AgxD3d12OwnerJobCommand(0u); }
  AgxD3d12OwnerJobBarrier(2u, 0u, 0u, 0u, 0u); AgxD3d12OwnerJobBarrierRange(2u, 0u, nullptr, 0, 0); /* global UAV */
  AgxD3d12OwnerJobCommand(5u);
  AgxD3d12OwnerJobDrawUav();
  AgxD3d12OwnerJobDrawRange((void *)0x5000, 0, 16, 1u | AGX_D3D12_JOB_SRC_VIEW); /* a pixel-stage UAV */
  AgxD3d12OwnerJobDrawRange(ARG, 0, 20, V | AGX_D3D12_JOB_SRC_IND_ARGS);
  AgxD3d12OwnerJobDrawRange(vertex, lo, lo + 64, V | AGX_D3D12_JOB_SRC_VB);
  AgxD3d12OwnerJobDrawRange(TARGET, 0, 4096, AGX_D3D12_JOB_SRC_TARGET);
  if (mode == UNPLACED) AgxD3d12OwnerJobUnplaced(0u);
  f.hoist = owner_expand_before_verdict();
  pipe_.renders = 1;
  AgxD3d12OwnerJobCommand(0u);
  AgxD3d12OwnerJobCommand(2u);
  AgxD3d12OwnerJobDispatchRange(vertex, 0, 4096, 1u); /* C6 writes R5's vertices: not C4's access */
  if (mode == THREAD) thread_id = 2;
  if (f.hoist) CHECK(owner_batch_kind(2u | 0x2000u | 0x4000u) == 0u);
  owner_batch_kind(2u | (mode == DRIVER ? 0x4000u : 0u));
  f.ta = owner_render_ta(0u);
  owner_batch_kind(1u);
  pipe_.renders = 0; ++pipe_.launches;
  thread_id = 1;
  AgxD3d12OwnerJobCommand(0u);
  if (mode == NESTED) AgxD3d12OwnerJobCrossEnd(&own, (void *)7, 1u);
  AgxD3d12OwnerJobCrossEnd(&own, (void *)7, 1u);
  return f;
}
#ifdef COST
int main() {
  AgxWin32Ov5Feature = COST;
  timespec a, b;
  clock_gettime(CLOCK_MONOTONIC, &a);
  for (unsigned f = 0; f < 2000u; ++f) {
    open_execution();
    for (unsigned c = 0; c < 200u; ++c) { /* 200 commands of 10 accesses */
      const unsigned draw = c & 1u;
      AgxD3d12OwnerJobCommand(draw ? 5u : 2u);
      for (unsigned r = 0; r < 10u; ++r) {
        const void *heap = (void *)(size_t)(0x10000u + 0x100u * (r + 10u * (c % 5u)));
        if (draw) AgxD3d12OwnerJobDrawRange(heap, 4096u * r, 4096u * r + 256u, V);
        else AgxD3d12OwnerJobDispatchRange(heap, 65536u + 4096u * r, 65536u + 4096u * r + 256u, r == 0u);
      }
      ++pipe_.launches;
      AgxD3d12OwnerJobCommand(0u);
      if (c % 25u == 24u) { owner_batch_kind(2u); owner_render_ta(0u); pipe_.renders = 1; owner_batch_kind(1u); pipe_.renders = 0; }
    }
    AgxD3d12OwnerJobCrossEnd(&own, (void *)7, 1u);
  }
  clock_gettime(CLOCK_MONOTONIC, &b);
  printf("%.1f\n", ((b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec)) / 2000.0 / 1000.0);
  return 0;
}
#else
int main(int argc, char **) {
  Frame f;
  /* off: no verdict, no proof state, no receipt row, no table sink */
  AgxWin32Ov2Feature = 1u; /* keeps the job tracker on */
  f = frame(VERTS, 0); CHECK(!f.hoist && !f.ta && !AgxD3d12OwnerJobTableSink());
  static const AGX_D3D12_TA_PROOF zero = {};
  CHECK(!memcmp(&owner_ta, &zero, sizeof(zero)) && !owner_ta_counts.Position);
  CHECK(owner_batch_kind(2u | 0x4000u) == owner_batch_kind(2u));
  AgxWin32Ov2Feature = 0u;
  CHECK(!AgxD3d12OwnerJobBarriersEnabled() && !owner_render_ta(0u) && !owner_batch_kind(1u));
  if (argc > 1) return 0;
  /* the feature alone turns everything on */
  AgxWin32Ov5Feature = 1u;
  CHECK(AgxD3d12OwnerJobTableSink());
  owner_admission = {}; owner_ta_counts = {};
  for (unsigned i = 0; i < 64u; ++i) { f = frame(VERTS, 0); CHECK(f.hoist && f.ta); }
  /* before: the tracker refuses all of them for the global UAV barrier (12); after: free */
  AgxD3d12OwnerJobExecution(1u);
  CHECK(before_row[0] == 3u && before_row[3] == 64u && before_row[4 + 7] == 64u && before_row[4] == 0u);
  CHECK(after_row[0] == 1u && after_row[3] == 64u && after_row[4] == 64u);
  /* the target C4 writes, one byte of it, is a vertex input */
  f = frame(TARGET, 4095); CHECK(!f.ta);
  f = frame(TARGET, 4096); CHECK(f.ta);
  f = frame((void *)0x4000, 0); CHECK(!f.ta);
  /* a query resolve is an exact write: beside the arguments it costs nothing, over a vertex input it refuses */
  f = frame(VERTS, 0, RESOLVE); CHECK(f.ta);
  f = frame(ARG, 71, RESOLVE); CHECK(!f.ta);
  f = frame(ARG, 72, RESOLVE); CHECK(f.ta);
  /* driver launches, unplaced tables, another thread, a nested replay, owner work pending from before */
  f = frame(VERTS, 0, DRIVER); CHECK(!f.ta);
  f = frame(VERTS, 0, UNPLACED); CHECK(!f.ta && !f.hoist);
  f = frame(VERTS, 0, THREAD); CHECK(!f.ta);
  f = frame(VERTS, 0, NESTED); CHECK(!f.ta && !f.hoist);
  f = frame(VERTS, 0, PENDING); CHECK(!f.ta && !f.hoist);
  pipe_.unexplained = 1u; f = frame(VERTS, 0); CHECK(!f.ta && !f.hoist); pipe_.unexplained = 0u;
  f = frame(VERTS, 0); CHECK(f.hoist && f.ta); /* none of that stays behind */
  /* an open compute batch with an unnamed launch: no hoist over it */
  open_execution(); dispatch(TARGET, 0, 4096, 1u);
  AgxD3d12OwnerJobCommand(5u); AgxD3d12OwnerJobDrawRange(ARG, 0, 20, V | AGX_D3D12_JOB_SRC_IND_ARGS);
  CHECK(owner_expand_before_verdict() == 1);
  pipe_.unexplained = 1u; CHECK(owner_expand_before_verdict() == 0); pipe_.unexplained = 0u;
  /* a table UAV of a dispatch that stores through no table is a read */
  AgxD3d12OwnerJobCommand(0u);
  AgxD3d12OwnerJobCommand(2u); AgxD3d12OwnerJobTaTableReads(); AgxD3d12OwnerJobDispatchTableRange(ARG, 0, 20, 1u);
  AgxD3d12OwnerJobTaRange(1u, VERTS, 0, 4, 1u); /* a counter */
  ++pipe_.launches; AgxD3d12OwnerJobCommand(0u);
  CHECK(!(owner_ta.Compute.R[1].Flags & 1u) && owner_ta.Compute.R[1].Heap == ARG);
  CHECK((owner_ta.Compute.R[2].Flags & 1u) && owner_ta.Compute.R[2].Heap == VERTS);
  AgxD3d12OwnerJobCommand(5u); AgxD3d12OwnerJobDrawTableRange(VERTS, 0, 4, V); AgxD3d12OwnerJobTaRange(0u, ARG, 0, 4, V | 1u);
  AgxD3d12OwnerJobCommand(0u);
  CHECK(owner_ta.Vertex.Count == 3u);
  AgxD3d12OwnerJobCrossEnd(&own, (void *)7, 1u);
  CHECK(!owner_ta.Open);
  return 0;
}
#endif
'''

OWNER_MUTANTS = [
    ('feature does not hoist', 'return AgxWin32Ov5Feature || owner_expand_before_env()', 'return owner_expand_before_env()'),
    ('always on', 'return AgxWin32Ov5Feature || owner_expand_before_env() ? TRUE : FALSE;', 'return TRUE;'),
    ('old verdict', 'AgxD3d12TaRefusal(&owner_ta, prelude, NULL, NULL) == 0u', 'AgxD3d12JobRenderTaRefusal(&owner_job_barriers, prelude) == 0u'),
    ('no proof at the verdict', '!owner_ta_strange() && AgxD3d12TaRefusal(&owner_ta, prelude, NULL, NULL) == 0u', '1'),
    ('draw not fed', '  if (owner_expand_before_on()) AgxD3d12TaDraw(&owner_ta, heap, lo, hi, uav, owner_ta_alias(heap));\n', ''),
    ('dispatch not fed', '  if (owner_expand_before_on()) AgxD3d12TaCompute(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));\n', ''),
    ('draw table not fed', '  if (owner_expand_before_on()) AgxD3d12TaDraw(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));\n', ''),
    ('dispatch table not fed', '  if (owner_expand_before_on()) AgxD3d12TaComputeTable(&owner_ta, heap, lo, hi, flags, owner_ta_alias(heap));\n', ''),
    ('no table sink', 'AgxD3d12OwnerJobTableFeed() || AgxWin32Ov5Feature ?', 'AgxD3d12OwnerJobTableFeed() ?'),
    ('unplaced not fed', '  if (owner_expand_before_on()) AgxD3d12TaUnplaced(&owner_ta, dispatch);\n', ''),
    ('commands not fed', '    else AgxD3d12TaCommandEnd(&owner_ta);\n', ''),
    ('alias dropped', 'return heap && owner_ta_heap_alias ? owner_ta_heap_alias(heap) : 0u;', 'return 0u;'),
    ('resolve is a read', 'AgxD3d12OwnerJobTaRange(1u, heap, lo, hi, 1u | AGX_D3D12_JOB_SRC_VIEW);', 'AgxD3d12OwnerJobTaRange(1u, heap, lo, hi, 0u);'),
    ('nested replay followed', '!owner_cross_depth && owner_ta_known', 'owner_ta_known'),
    ('pending copies followed', '!owner->PendingCopies && !owner->PendingDispatches && !owner->UploadDeferred &&', '!owner->UploadDeferred &&'),
    ('open driver work followed', '!AgxWin32AsahiContextUnexplained(owner->Context) ? 1u : 0u);\n  if (owner_cross_depth++)', '1 ? 1u : 0u);\n  if (owner_cross_depth++)'),
    ('replay end keeps the state', '  if (owner_expand_before_on()) AgxD3d12TaReset(&owner_ta);\n', ''),
    ('other thread', 'return owner_cross_depth != 1u || GetCurrentThreadId() != owner_cross_thread;', 'return owner_cross_depth != 1u;'),
    ('driver bit dropped', 'unexplained = kind & 0x4000u;', 'unexplained = 0u;'),
    ('expansion bit dropped', 'expansion = kind & 0x2000u,', 'expansion = 0u,'),
    ('expansion in the accounting', '    if (expansion) {\n', '    if (0) {\n'),
    ('hoist without the proof', '  if (eb == AGX_D3D12_JOB_EB_HOIST)\n    eb = ', '  if (0)\n    eb = '),
    ('hoist over driver work', 'AgxWin32AsahiContextUnexplained(owner_cross_owner->Context) ? 1u : 0u', '0 ? 1u : 0u'),
    ('no after row', 'AgxD3d12TaNote(&owner_ta_counts, reason, &x, &y);', ''),
    ('positions never restart', '  owner_ta_counts.Position = 0u;\n', ''),
]


def once(text, old, new):
    assert text.count(old) == 1, (text.count(old), old)
    return text.replace(old, new)


def build_run(tmp, name, source, includes, flags=(), args=(), cxx=False, sanitize=True):
    src = Path(tmp) / (name + ('.cpp' if cxx else '.c'))
    src.write_text(source)
    exe = Path(tmp) / name
    cmd = ['clang++', '-std=c++17'] if cxx else ['clang', '-std=c99', '-Wall', '-Wextra', '-Werror']
    built = subprocess.run([*cmd, '-Wno-unused-function', *(['-fsanitize=address,undefined', '-fno-sanitize-recover=all'] if sanitize else []),
                            *flags, *(f'-I{i}' for i in includes), str(src), '-o', str(exe)], capture_output=True, text=True)
    if built.returncode:
        raise AssertionError(built.stderr[:6000])
    return subprocess.run([str(exe), *args], capture_output=True, text=True)


def owner_region(owner):
    return owner[owner.index('static SRWLOCK owner_job_barriers_lock = SRWLOCK_INIT;'):owner.index('static void owner_batch_deps(')]


class TaProof(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='ta-proof-')
        self.addCleanup(self.tmp.cleanup)

    def test_rules(self):
        r = build_run(self.tmp.name, 'proof', PROOF_PROGRAM, [D3D12])
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)

    def test_planted_rules(self):
        text = PROOF.read_text()
        mutant = Path(self.tmp.name) / 'm'
        mutant.mkdir()
        for name, old, new in PROOF_MUTANTS:
            with self.subTest(name):
                (mutant / PROOF.name).write_text(once(text, old, new))
                r = build_run(self.tmp.name, 'mut', PROOF_PROGRAM, [mutant, D3D12], ['-Wno-unused', '-Wno-unused-parameter'])
                self.assertNotEqual(r.returncode, 0, name)


class Owner(unittest.TestCase):
    """the real tracker / hook functions of agx_d3d12_windows.cpp over a model of one frame"""
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix='ta-owner-')
        self.addCleanup(self.tmp.cleanup)
        self.owner = OWNER.read_text()

    def run_owner(self, region, flags=(), args=(), sanitize=True):
        return build_run(self.tmp.name, 'owner', OWNER_PRELUDE + region + OWNER_PROGRAM, [D3D12], flags, args, True, sanitize)

    def test_frame(self):
        r = self.run_owner(owner_region(self.owner))
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr[:3000])

    def test_planted_wiring(self):
        region = owner_region(self.owner)
        for name, old, new in OWNER_MUTANTS:
            with self.subTest(name):
                r = self.run_owner(once(region, old, new))
                self.assertNotEqual(r.returncode, 0, name)

    def test_cost(self):
        """2000 accesses in 200 commands and 8 render-after-compute pairs a frame, tracker off (2) and on; printed with
        TA_PROOF_COST=1, bounded loosely so that a quadratic feed is noticed"""
        us = {}
        region = owner_region(self.owner)
        for on in ('0', '1'):
            r = self.run_owner(region, ['-O2', '-DNDEBUG', '-DCOST=' + on], sanitize=False)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr[:3000])
            us[on] = float(r.stdout)
        if os.environ.get('TA_PROOF_COST'):
            print(f'\nper frame: feature off {us["0"]} us, on {us["1"]} us')
        self.assertLess(us['1'], 5000.0)


class Wiring(unittest.TestCase):
    def test_replay_feeds(self):
        d = DDI.read_text()
        for line in ('AgxD3d12OwnerJobHeapAlias(JobHeapAlias);',
                     'JobStageRanges(AgxD3d12OwnerJobDispatchRange, dispatch, 0u, 2u, no_store);',
                     'JobStageCounters(AgxD3d12OwnerJobDispatchRange, dispatch, 0u);',
                     'JobStageCounters(sink, d.vs_bind, vertex);', 'JobStageCounters(sink, d.ps_bind, 0u);',
                     '(q.type == 3u ? 88u : 8u));',
                     '(h->tiles ? AGX_D3D12_TA_HEAP_TILED : 0u) | (h->presentation ? AGX_D3D12_TA_HEAP_SHARED : 0u)',
                     '(view && view->kind == kDescriptorUavTexture ? 0u : mark)'):
            self.assertEqual(d.count(line), 1, line)
        # the table mark precedes the heap walk of the same dispatch
        replay = d[d.index('HRESULT ReplayDispatch('):]
        replay = replay[:replay.index('\n}\n')]
        self.assertLess(replay.index('AgxD3d12OwnerJobTaTableReads();'), replay.index('SetStageHeap('))
        # a heap table holds no CBV the walk could skip in silence; with
        # binding tier 3 the walk takes CBVs too
        self.assertIn('if ((binding.kind == DXBC_BINDING_CBV && !DirectHeaps()) || (slot >= kHeapRanges && slot >= range_slots)) return 5u;', d)
        self.assertIn('!(live && view->kind == kDescriptorCbv)) || !view->heap) continue;', d)

    def test_resolve_scope(self):
        o = OWNER.read_text()
        fn = o[o.index('extern "C" HRESULT AgxD3d12OwnerResolveQueries('):]
        fn = fn[:fn.index('\n}\n')]
        # a drain of earlier, deferred resolves is not this resolve's exact write
        self.assertLess(fn.index('owner_resolve_drain(owner, kResolveDrainNative);'), fn.index('} resolving(pipe);'))
        self.assertLess(fn.index('} resolving(pipe);'), fn.index('get_query_result_resource', fn.index('} resolving(pipe);')))
        self.assertIn('~Resolving() { AgxWin32AsahiContextResolving(Pipe, 0); }', fn)

    def test_replaced_shader_may_store(self):
        o = OWNER.read_text()
        for store in ('compute->UavNoStore = dxbc_nir_uav_no_store(nir);', ' local.UavNoStore=state.uav_no_store;'):
            at = o.index(store)
            self.assertIn('#ifndef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD', o[at - 120:at])


STORE_PROGRAM = CHECK + r'''
#include "nir.h"
#include "nir_builder.h"
#include "dxbc_to_nir.h"
FUNCTION
static const nir_shader_compiler_options options = {0};
static nir_builder begin(void) { return nir_builder_init_simple_shader(MESA_SHADER_COMPUTE, &options, "store"); }
static uint32_t finish(nir_builder *b) { uint32_t m = dxbc_nir_uav_no_store(b->shader); ralloc_free(b->shader); return m; }
#define ALL 0x800000ffu
int main(void) {
  glsl_type_singleton_init_or_ref();
  CHECK(dxbc_nir_uav_no_store(NULL) == 0u);
  nir_builder b = begin();
  nir_def *z = nir_imm_int(&b, 0);
  nir_load_ssbo(&b, 1, 32, nir_imm_int(&b, 3), z, .align_mul = 4); /* reads store nothing */
  nir_image_load(&b, 4, 32, nir_imm_int(&b, 2), nir_imm_ivec4(&b, 0, 0, 0, 0), z, z, .image_dim = GLSL_SAMPLER_DIM_2D);
  CHECK(finish(&b) == ALL);
  b = begin(); z = nir_imm_int(&b, 0);
  nir_store_ssbo(&b, z, nir_imm_int(&b, 3), z, .align_mul = 4);
  CHECK(finish(&b) == (ALL & ~8u));
  b = begin(); z = nir_imm_int(&b, 0);
  nir_ssbo_atomic(&b, 32, nir_imm_int(&b, DXBC_NIR_UAV_COUNTER_SLOT + 5), z, z, .atomic_op = nir_atomic_op_iadd); /* counter of u5 */
  CHECK(finish(&b) == (ALL & ~32u));
  b = begin(); z = nir_imm_int(&b, 0);
  nir_image_store(&b, nir_imm_int(&b, 1), nir_imm_ivec4(&b, 0, 0, 0, 0), z, nir_imm_ivec4(&b, 1, 2, 3, 4), z, .image_dim = GLSL_SAMPLER_DIM_2D);
  CHECK(finish(&b) == (ALL & ~2u));
  b = begin(); z = nir_imm_int(&b, 0);
  nir_bindless_image_store(&b, nir_bindless_image_agx(&b, z), nir_imm_ivec4(&b, 0, 0, 0, 0), z, nir_imm_ivec4(&b, 1, 2, 3, 4), z, .image_dim = GLSL_SAMPLER_DIM_BUF);
  CHECK(finish(&b) == 0xffu); /* through a table: every table UAV, no direct slot */
  b = begin(); z = nir_imm_int(&b, 0);
  nir_store_ssbo(&b, z, nir_load_local_invocation_index(&b), z, .align_mul = 4);
  CHECK(finish(&b) == 0u); /* a slot chosen at run time */
  b = begin(); z = nir_imm_int(&b, 0);
  nir_store_ssbo(&b, z, nir_imm_int(&b, DXBC_NIR_SRV_SSBO_SLOT), z, .align_mul = 4);
  CHECK(finish(&b) == 0u);
  b = begin();
  nir_store_global(&b, nir_imm_int(&b, 1), nir_imm_int64(&b, 0x1500000000ll), .align_mul = 4);
  CHECK(finish(&b) == 0u);
  return 0;
}
'''
STORE_MUTANTS = [
    ('store_ssbo source', 'case nir_intrinsic_store_ssbo: source = 1; break;', 'case nir_intrinsic_store_ssbo: break;'),
    ('dynamic slot', 'if (!nir_src_is_const(intr->src[source])) return 0;', 'if (!nir_src_is_const(intr->src[source])) continue;'),
    ('counter slot', 'slot -= DXBC_NIR_UAV_COUNTER_SLOT;', 'continue;'),
    ('table store', 'none &= ~DXBC_NIR_NO_TABLE_STORE;', ''),
    ('unknown store', 'return 0; /* global, deref and anything new */', 'continue;'),
    ('slot out of range', 'if (slot >= DXBC_UAV_DIMENSION_SLOTS) return 0;', 'if (slot >= DXBC_UAV_DIMENSION_SLOTS) continue;'),
    ('direct store', 'none &= ~(1u << slot);', ''),
]


class StoreMask(unittest.TestCase):
    """the real dxbc_nir_uav_no_store over built NIR"""
    def test_mask(self):
        from test_d3d10_shader_fields_init import local_tree
        from test_dxbc_to_nir import BREW_LINK, HOST_LIBS, host_flags
        from test_dxil_to_nir import MESA_LIBS
        build, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
        text = DXBC_C.read_text()
        fn = text[text.index('uint32_t dxbc_nir_uav_no_store('):]
        fn = fn[:fn.index('\n}\n') + 3]
        with tempfile.TemporaryDirectory(prefix='ta-store-') as tmp:
            def run(body):
                (Path(tmp) / 's.c').write_text(STORE_PROGRAM.replace('FUNCTION', body))
                r = subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wno-unused-function', *host_flags(build),
                                    '-I', str(DXBC_C.parent), '-I', str(mesa / 'src'), '-I', str(build / 'src'),
                                    str(Path(tmp) / 's.c'), '-o', str(Path(tmp) / 's'), *(str(build / p) for p in MESA_LIBS),
                                    '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread', *HOST_LIBS, *BREW_LINK],
                                   capture_output=True, text=True)
                self.assertEqual(r.returncode, 0, r.stderr[:4000])
                return subprocess.run([str(Path(tmp) / 's')], capture_output=True, text=True)
            r = run(fn)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            for name, old, new in STORE_MUTANTS:
                with self.subTest(name):
                    self.assertNotEqual(run(once(fn, old, new)).returncode, 0, name)


if __name__ == '__main__':
    unittest.main()
