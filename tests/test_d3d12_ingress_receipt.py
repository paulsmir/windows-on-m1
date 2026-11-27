"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C84 receipt diagnostic (mode 2, architect ruling 2026-11-27 point 5): per Execute exactly one ingress signal on the
queue's second context (the queue context untouched), one non-blocking read, and for a pending ingress an OS wait armed
with hAsyncEvent (never a blocking wait or a poll on the Execute thread); one persistent worker per queue only waits on
those events (no runtime call), emits the receipt in push order, and drains pending entries with the shutdown code
before the fences are destroyed. The swapchain flag follows every recorded write of a presentation resource (RTV bind,
clear, copy, resolve) and is reset with the list; the position resets at Present. Everything sits under
APPLE_AGX_D3D12_DIAG_INGRESS. The FIFO refuses a full ring and a non-monotonic value; the analysis tool reports the
facts and the fixed ETW check.
"""
import io
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
RING = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ingress_ring.h'
sys.path.insert(0, str(ROOT / 'tools'))


def body(text, name):
    start = text.index(name)
    brace = text.index('{', start); depth = 1; end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[start:end]


@unittest.skipUnless(shutil.which('cc') or shutil.which('clang'), 'no host C compiler')
class Ring(unittest.TestCase):
    def test_fifo(self):
        src = r'''
#include <assert.h>
#include <string.h>
#include "agx_d3d12_ingress_ring.h"
static AgxD3d12IngressRing r;
int main(void) {
  AgxD3d12IngressEntry e, h; unsigned i;
  memset(&r, 0, sizeof(r)); memset(&e, 0, sizeof(e));
  assert(!AgxD3d12IngressRingPeek(&r, &h) && !AgxD3d12IngressRingPop(&r));
  for (i = 1; i <= AGX_D3D12_INGRESS_RING_ENTRIES; ++i) { e.value = i; e.sequence = 100 + i; assert(AgxD3d12IngressRingPush(&r, &e)); }
  e.value = 999; assert(!AgxD3d12IngressRingPush(&r, &e));            /* full */
  assert(AgxD3d12IngressRingPeek(&r, &h) && h.value == 1 && h.sequence == 101);
  assert(AgxD3d12IngressRingPop(&r));
  e.value = 5; assert(!AgxD3d12IngressRingPush(&r, &e));              /* not above the tail (256) */
  e.value = 257; assert(AgxD3d12IngressRingPush(&r, &e));             /* wraps */
  for (i = 2; i <= 257; ++i) { assert(AgxD3d12IngressRingPeek(&r, &h) && h.value == i); assert(AgxD3d12IngressRingPop(&r)); }
  assert(r.count == 0 && r.pushed == 257 && r.popped == 257 && r.refused == 2);
  assert(AgxD3d12IngressWaitUs(1000, 25000000 + 1000, 24000000) == 1041666u);
  assert(AgxD3d12IngressWaitUs(5, 4, 24000000) == 0u);
  assert(AgxD3d12IngressWaitUs(0, 0xffffffffffffull, 1) == 0xfffffff0u);
  assert(AgxD3d12IngressWaitUs(0, 10, 0) == 0u);
  return 0;
}
'''
        cc = shutil.which('cc') or shutil.which('clang')
        with tempfile.TemporaryDirectory() as d:
            p = pathlib.Path(d)
            (p / 't.c').write_text(src)
            subprocess.run([cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', str(RING.parent),
                            str(p / 't.c'), '-o', str(p / 't')], check=True)
            subprocess.run([str(p / 't')], check=True)


class Ddi(unittest.TestCase):
    src = DDI.read_text()

    def test_one_signal_one_read_async_wait(self):
        ex = body(self.src, 'static void IngressReceiptExecute(')
        self.assertEqual(ex.count('pfnSignalSynchronizationObjectFromGpuCb(device->runtime.handle, &signal)'), 1)
        self.assertIn('signal.hContext = queue->ingress.second;', ex)
        self.assertNotIn('queue->context', ex)                     # the queue context is left untouched
        self.assertEqual(ex.count('*queue->ingress.value[1]'), 1)   # the single read
        self.assertNotRegex(ex, r'\bfor \(;;\)|\bwhile \(|Sleep\(|YieldProcessor')
        self.assertIn('wait.hAsyncEvent = event;', ex)              # never a blocking CPU wait
        self.assertLess(ex.index('AgxD3d12IngressRingPush('), ex.index('ReleaseSemaphore(queue->ingress_items'))

    def test_worker_waits_only_on_events(self):
        wk = body(self.src, 'static DWORD WINAPI IngressReceiptWorker(')
        self.assertNotIn('pfn', wk)                                   # no runtime callback from the worker
        self.assertIn('WaitForMultipleObjects(2, pass, FALSE, INFINITE)', wk)
        self.assertIn('AGX_D3D12_INGRESS_WAIT_SHUTDOWN', wk)
        destroy = body(self.src, 'static void IngressProbeDestroy(')
        self.assertLess(destroy.index('IngressReceiptStop(queue);'), destroy.index('AgxD3d12IngressProbeDestroyFences('))
        stop = body(self.src, 'static void IngressReceiptStop(')
        self.assertLess(stop.index('SetEvent(queue->ingress_stop);'), stop.index('WaitForSingleObject(queue->ingress_worker, INFINITE);'))

    def test_swapchain_flag_and_position(self):
        for fn, pin in (('static VOID APIENTRY OMSetRenderTargets(', 'list->rtv[i].heap->presentation) list->ingress_swapchain = 1;'),
                        ('static VOID APIENTRY ClearRenderTargetView(', 'if (rtv->heap->presentation) list->ingress_swapchain = 1;'),
                        ('static VOID APIENTRY ResourceCopy(', 'd->heap->presentation) list->ingress_swapchain = 1;'),
                        ('static VOID APIENTRY CopyTextureRegion(', 'dst.resource->heap->presentation) list->ingress_swapchain = 1;'),
                        ('static VOID APIENTRY ResolveSubresource(', 'd->heap->presentation) list->ingress_swapchain = 1;')):
            self.assertIn(pin, body(self.src, fn), fn)
        self.assertIn('list->ingress_swapchain = 0;', body(self.src, 'static VOID APIENTRY ResetCommandList('))
        self.assertIn('queue->ingress_position = 0u;', body(self.src, 'static VOID APIENTRY Present('))

    def test_all_under_the_define(self):
        for site in ('#include "agx_d3d12_ingress_ring.h"', 'UINT ingress_swapchain;', 'list->ingress_swapchain = 0;',
                     'queue->ingress_position = 0u;', 'static void IngressReceiptExecute(',
                     'if (list->rtv[i].heap && list->rtv[i].heap->presentation)'):
            i = self.src.index(site)
            guard = self.src.rfind('#if', 0, i)
            self.assertLess(self.src.rfind('#endif', 0, i), guard, site)
            self.assertIn('APPLE_AGX_D3D12_DIAG_INGRESS', self.src[guard:self.src.index('\n', guard)], site)


class Analysis(unittest.TestCase):
    @staticmethod
    def line(seq, pending, swap, pos, qpc, wait):
        w = [seq, seq, pending, swap, pos, qpc & 0xffffffff, qpc >> 32, wait]
        return 'measure-d3d12-ingress-exec hr=0x00000000 pid=1 tid=2 session=1 qpc=1 ' + ' '.join(f'{x:08x}' for x in w) + '\n'

    def run_s(self, rows, jobs=None, hz=None):
        import agx_ingress_exec as t
        out = io.StringIO()
        return t.summary(t.receipts(rows), hz, jobs, out), out.getvalue()

    def test_facts_and_etw_check(self):
        rows = [self.line(i, 1 if i % 10 else 0, 1 if i % 4 == 0 else 0, i % 4, 1000 + i, 20000 + 100 * i) for i in range(1, 101)]
        r, o = self.run_s(rows)
        self.assertEqual(r['etw'], 'CONSISTENT', o)
        self.assertIn('INGRESS_EXEC n 100 pending 90 share 0.900', o)
        rows = [self.line(i, 1 if i % 3 == 0 else 0, 0, 0, 1000 + i, 300) for i in range(1, 101)]
        self.assertEqual(self.run_s(rows)[0]['etw'], 'CONTRADICTS')
        rows = [self.line(1, 1, 0, 0, 10, 0xfffffffe)]
        self.assertIn("codes {'shutdown': 1}", self.run_s(rows)[1])

    def test_price(self):
        hz = 1_000_000   # 1 tick = 1 us
        # two frames; frame 0: Execute issued at 0, waits 5000 us, job submitted at 100, started at 2000 -> delay 3100 us
        rows = [self.line(1, 1, 1, 0, 0, 5000), self.line(2, 0, 0, 1, 10000, 0)]
        jobs = [(100, 2000, 0), (10100, 10200, 1)]
        r, o = self.run_s(rows, jobs, hz)
        self.assertIn('C2_PRICE frames 2 mean 1.550 ms/frame', o)
        self.assertIn('N_PRICE frames 2 mean 1.550 ms/frame', o)
        rows = [self.line(1, 1, 0, 0, 0, 5000), self.line(2, 0, 0, 1, 10000, 0)]
        r, o = self.run_s(rows, jobs, hz)
        self.assertIn('N_PRICE frames 2 mean 0.000 ms/frame', o)


class PriceClocks(unittest.TestCase):
    """EXP3027 (C84R): C2_PRICE 333075 ms/frame and frame 177 ms on a 55.9 fps run - the frame period came from the range
    of a GPU-start word that is not on the QPC axis, and a job without a mapped start still priced. The period now comes
    from the presents (passed in) and a first job with no mapped GPU start skips its Execute."""
    def test_frame_period_from_presents_and_unmapped_first_job(self):
        import agx_ingress_exec as t
        hz = 1_000_000
        rows = [Analysis.line(1, 1, 1, 0, 0, 5000), Analysis.line(2, 1, 1, 0, 10000, 5000)]
        jobs = [(100, 2000, 0), (10100, None, 1)]       # Execute 2's first job has no mapped GPU start
        out = io.StringIO()
        t.summary(t.receipts(rows), hz, jobs, out, frame_ms=17.9)
        o = out.getvalue()
        self.assertIn('C2_PRICE frames 2 mean 1.550 ms/frame share 0.0866 (frame 17.900 ms', o)
        self.assertIn('pending Executes skipped for an unmapped first job 1', o)


class Exp3027Shape(unittest.TestCase):
    """EXP3027 (C84R, GM 55.9 fps): a 40-present slice of the real gm3027ir UMD log (receipts only; jobs selected with their
    own UMD submits by the full-log order/VA pairing). The first tool printed C2_PRICE 183616.765 ms/frame, frame 17695.783 ms
    on this slice (333075 ms/frame on the whole log): sane magnitudes are required - frame 15-25 ms, price below one frame,
    VA pairing 1.0, idle estimate below one frame."""
    def test_slice_magnitudes(self):
        tools = pathlib.Path(__file__).resolve().parents[1] / 'tools'
        fx = pathlib.Path(__file__).resolve().parent / 'fixtures_exp3027_ingress_slice.log'
        r = subprocess.run([sys.executable, str(tools / 'agx_ingress_exec.py'), str(fx), '--jobs'], capture_output=True, text=True)
        o = r.stdout
        m = re.search(r'C2_PRICE frames (\d+) mean ([0-9.]+) ms/frame share ([0-9.]+) \(frame ([0-9.]+) ms', o)
        self.assertIsNotNone(m, o)
        frames, mean, share, frame = int(m.group(1)), float(m.group(2)), float(m.group(3)), float(m.group(4))
        self.assertTrue(15.0 <= frame <= 25.0, o)
        self.assertTrue(0.0 < mean < frame and 0.0 < share < 1.0, o)
        self.assertIn('va_match 1.0000', o)
        i = re.search(r'C2_IDLE n \d+ .* mean ([0-9.]+) ms/frame', o)
        self.assertIsNotNone(i, o)
        self.assertTrue(0.0 <= float(i.group(1)) < frame, o)   # the slice starts without the earlier backlog: no tighter bound


if __name__ == '__main__':
    unittest.main()
