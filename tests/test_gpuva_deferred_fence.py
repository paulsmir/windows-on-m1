"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
DFW, deferred fence wait (gap review 2026-12-04, sections 54.3 / 55.2; mesa/winsys/agx_win32_gpuva.c):
binding a new buffer waited on the application's thread for the page-table build of that buffer (0.31 s of
GravityMark's scored frame 2), although Windows requires that fence only before the first submission that uses
the mapping. With AGX_WIN32_GPUVA_SPACE.DeferBindWait set, Bind remembers the fence on the buffer and the first
submission naming it waits. This test drives the module with mock callbacks and fails if:
- with the switch off the call order is not today's (Bind waits at once, nothing is remembered);
- with the switch on Bind still waits, a submission is sent before the fences of the buffers it names were waited
  for, a submission waits for more than the highest fence it needs or waits twice for a fence already covered,
  or a submission naming only earlier buffers waits for a later buffer's fence;
- a failed wait at submission does not stop the space and refuse the submission (an unfinished page-table build has
  unknown ownership), or leaks, or reaches the kernel's submit callback;
- an address is freed (Unbind / UnbindAfter) while its buffer's build is still pending, or Settle does not wait
  exactly once.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
W = ROOT / 'drivers/apple-agx/mesa/winsys'

CODE = r'''
#include "agx_win32_gpuva.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char log[256];
  unsigned n, fail_wait;
  uint64_t next_va, next_fence, waited[16];
  unsigned waits, submits, frees;
} MOCK;
static void note(MOCK *m, char c) { assert(m->n < sizeof(m->log) - 1); m->log[m->n++] = c; }
static int m_reserve(void *c, uint64_t bytes, uint64_t lo, uint64_t hi, uint64_t *va) {
  MOCK *m = c; (void)lo; (void)hi; note(m, 'R');
  *va = m->next_va; m->next_va += bytes; return 1;
}
static int m_map(void *c, uint64_t a, uint64_t va, uint64_t pages, unsigned p, uint64_t *fence) {
  MOCK *m = c; (void)a; (void)va; (void)pages; (void)p; note(m, 'M');
  *fence = m->next_fence++; return 2;
}
static int m_free(void *c, uint64_t va, uint64_t bytes) { MOCK *m = c; (void)va; (void)bytes; note(m, 'F'); ++m->frees; return 1; }
static int m_resident(void *c, const uint64_t *h, unsigned n, uint64_t *fence) {
  MOCK *m = c; (void)h; (void)n; note(m, 'r'); *fence = 0; return 1;
}
static int m_wait(void *c, uint64_t fence) {
  MOCK *m = c; note(m, 'W'); assert(m->waits < 16); m->waited[m->waits++] = fence; return !m->fail_wait;
}
static int m_submit(void *c, const uint64_t *w, unsigned wn, uint64_t va, uint32_t bytes, const void *pd,
                    uint32_t pb, uint64_t *fence) {
  MOCK *m = c; (void)w; (void)wn; (void)va; (void)bytes; (void)pd; (void)pb; note(m, 'S');
  *fence = 100u + m->submits++; return 1;
}
static int m_wait_render(void *c, uint64_t f) { (void)f; note((MOCK *)c, 'w'); return 1; }
static int m_evict(void *c, const uint64_t *h, unsigned n) { (void)h; (void)n; note((MOCK *)c, 'E'); return 1; }
static const AGX_WIN32_GPUVA_OPS ops = {m_reserve, m_map, m_free, m_resident, m_wait, m_submit, m_wait_render,
                                        m_evict, NULL, NULL, NULL, NULL};
static void start(MOCK *m, AGX_WIN32_GPUVA_SPACE *s, unsigned defer) {
  memset(m, 0, sizeof(*m)); m->next_va = 0x20000; m->next_fence = 10;
  assert(AgxWin32GpuvaInit(s, &ops, m));
  s->DeferBindWait = defer;
}
static void drain(AGX_WIN32_GPUVA_SPACE *s) {
  while (s->Held || s->OlderCount) {
    uint64_t f = s->OlderCount ? s->Older[0].Fence : s->RenderFence;
    assert(AgxWin32GpuvaRetire(s, f));
  }
}

int main(void) {
  MOCK m; AGX_WIN32_GPUVA_SPACE s; uint64_t done = 0;
  AGX_WIN32_GPUVA_BO a, b, c;
  const AGX_WIN32_GPUVA_BO *ra[] = {&a}, *rab[] = {&a, &b};

  /* switch off: today's order - reserve, map, wait at once; nothing remembered */
  start(&m, &s, 0); memset(&a, 0, sizeof(a));
  assert(AgxWin32GpuvaBind(&s, &a, 17, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  assert(!strcmp(m.log, "RMW") && m.waited[0] == 10 && a.PagingFence == 0 && s.DeferredBinds == 0);
  assert(AgxWin32GpuvaSubmit(&s, ra, 1, &a, 64, NULL, 0, "draw", 4, &done));
  assert(!strcmp(m.log, "RMWrS") && m.waits == 1 && s.DeferredWaits == 0);
  drain(&s);

  /* switch on: three binds do not wait */
  start(&m, &s, 1); memset(&a, 0, sizeof(a)); memset(&b, 0, sizeof(b)); memset(&c, 0, sizeof(c));
  assert(AgxWin32GpuvaBind(&s, &a, 17, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  assert(AgxWin32GpuvaBind(&s, &b, 19, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  assert(AgxWin32GpuvaBind(&s, &c, 23, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  assert(!strcmp(m.log, "RMRMRM") && m.waits == 0 && s.DeferredBinds == 3);
  assert(a.PagingFence == 10 && b.PagingFence == 11 && c.PagingFence == 12);
  /* a submission naming only the first buffer waits for its fence, not for the later ones, before MakeResident */
  assert(AgxWin32GpuvaSubmit(&s, ra, 1, &a, 64, NULL, 0, "draw", 4, &done));
  assert(!strcmp(m.log, "RMRMRMWrS") && m.waits == 1 && m.waited[0] == 10 && s.PagingDone == 10);
  /* naming the second too: one wait for the highest pending fence; then nothing is pending for them */
  assert(AgxWin32GpuvaSubmit(&s, rab, 2, &a, 64, NULL, 0, "draw", 4, &done));
  assert(m.waits == 2 && m.waited[1] == 11 && s.PagingDone == 11);
  assert(AgxWin32GpuvaSubmit(&s, rab, 2, &a, 64, NULL, 0, "draw", 4, &done));
  assert(m.waits == 2 && s.DeferredWaits == 2);
  /* Settle: exactly one wait for the third buffer, then none */
  assert(AgxWin32GpuvaSettle(&s, &c) && m.waits == 3 && m.waited[2] == 12);
  assert(AgxWin32GpuvaSettle(&s, &c) && m.waits == 3);
  drain(&s);

  /* switch on: an address is not freed under a pending build - the wait comes before the free */
  start(&m, &s, 1); memset(&a, 0, sizeof(a));
  assert(AgxWin32GpuvaBind(&s, &a, 17, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  assert(AgxWin32GpuvaUnbind(&s, &a));
  assert(!strcmp(m.log, "RMWF") && m.waited[0] == 10 && !a.Bound && !a.PagingFence);

  /* switch on: a failed wait at submission stops the space, refuses, and never reaches submit */
  start(&m, &s, 1); memset(&a, 0, sizeof(a));
  assert(AgxWin32GpuvaBind(&s, &a, 17, 0x10000, 0, AGX_GPUVA_MAP_WRITE));
  m.fail_wait = 1;
  assert(!AgxWin32GpuvaSubmit(&s, ra, 1, &a, 64, NULL, 0, "draw", 4, &done));
  assert(s.Terminal && !s.Held && m.submits == 0 && !done && !strcmp(m.log, "RMW"));
  assert(!AgxWin32GpuvaSettle(&s, &a) && !AgxWin32GpuvaUnbind(&s, &a) && m.frees == 0);
  return 0;
}
'''


class GpuvaDeferredFence(unittest.TestCase):
    def test_deferred_fence_bookkeeping(self):
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            (p / 'test.c').write_text(CODE)
            z = subprocess.run(['clang', '-std=c11', '-Wall', '-Werror', '-fsanitize=address,undefined',
                                '-I' + str(W), '-I' + str(ROOT / 'drivers/apple-agx/shared/include'),
                                str(p / 'test.c'), str(W / 'agx_win32_gpuva.c'), '-o', str(p / 'test')],
                               capture_output=True, text=True)
            self.assertEqual(z.returncode, 0, z.stderr)
            z = subprocess.run([str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(z.returncode, 0, z.stderr)

    def test_switch_wiring_and_destroy_order(self):
        """The switch is exactly APPLE_AGX_D3D12_DEFER_BIND_WAIT=1 and is read where the owner configures the space;
        the buffer-destroy path settles a pending build BEFORE the allocation is destroyed (the address is freed
        only after); the counter receipt exists only with the switch on."""
        owner = (W / 'agx_d3d12_windows.cpp').read_text()
        bo = (W / 'agx_win32_asahi_bo.c').read_text()
        fn = owner[owner.index('static void configure_defer_bind_wait('):]
        fn = fn[:fn.index('\n}\n')]
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_D3D12_DEFER_BIND_WAIT", value, sizeof(value)) == 1 && '
                      "value[0] == '1'", fn)
        self.assertEqual(owner.count('"APPLE_AGX_D3D12_DEFER_BIND_WAIT"'), 1)
        self.assertLess(owner.index('    configure_submission_window(owner);\n'),
                        owner.index('    configure_defer_bind_wait(owner);\n'))
        self.assertIn('if (owner->Backend.Gpuva.DeferBindWait)\n    receipt("measure-d3d12-defer-bind"', owner)
        settle = bo.index('!AgxWin32GpuvaSettle(&b->Gpuva,&bo->Gpuva)) return 0;')
        destroy = bo.index('if(AgxWin32NativeDeviceDestroyBo(&b->Buffers,&bo->Backing)!=AgxWin32NativeDeviceSuccess) {', settle)
        unbind = bo.index('if(bo->Gpuva.Bound && !AgxWin32GpuvaUnbind(&b->Gpuva,&bo->Gpuva))', destroy)
        self.assertLess(settle, destroy)
        self.assertLess(destroy, unbind)
        self.assertEqual(bo.count('AgxWin32GpuvaSettle('), 1)


if __name__ == '__main__':
    unittest.main()
