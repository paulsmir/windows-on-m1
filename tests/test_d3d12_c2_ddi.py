"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C84 C2 prototype in the D3D12 DDI (APPLE_AGX_D3D12_INGRESS_PROBE=3, diagnostic builds only; D3D12-C84 REVISION 2
TRANSLATION (C2) steps 1-7):
- the production build is provably unchanged: with APPLE_AGX_D3D12_DIAG_INGRESS undefined the DDI source reduces to the
  standing candidate's text (c96dd5862) byte for byte, and to the pinned immediate Execute path in any checkout;
- every C2 and present-receipt site sits under the define;
- the hot path adds exactly one ingress signal (second context only) and one non-blocking read; no poll, no sleep, no
  blocking CPU wait on the Execute thread; a pending ingress arms hAsyncEvent;
- a deferred entry is replayed by the worker with the immediate path's sequence, its egress is signalled only after
  its own replay, and the queue context waits on the egress before Execute returns (the app's fence never passes before
  deferred work); the egress context is a device context, never a runtime queue context;
- lists are deep-copied at deferral (a list may be Reset right after Execute) and replayed as replay lists;
- destroy stops the worker before the second context's fences go; the worker checks stop before every replay;
- the Present's owner work queues behind deferred Executes; the present receipts are emitted with the switch off too.
"""
import pathlib
import re
import shutil
import subprocess
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
BASE = 'c96dd5862'  # standing candidate head this prototype is built on (package line 3015)
DEFINE = 'APPLE_AGX_D3D12_DIAG_INGRESS'

IMMEDIATE_EXECUTE = '''static VOID APIENTRY ExecuteCommandLists(D3D12DDI_HCOMMANDQUEUE handle, UINT count, const D3D12DDI_HCOMMANDLIST *lists) {
    auto *queue = static_cast<AgxD3d12CommandQueue *>(handle.pDrvPrivate);
#ifdef APPLE_AGX_D3D12_NATIVE_OWNER
    if (!count) return;
    if (!queue || !queue->device || !queue->context || !lists) {
        ReportRejectedQueueError(handle, E_INVALIDARG);
        return;
    }
    for (UINT i = 0; i < count; ++i) {
        const auto *list = static_cast<const AgxD3d12CommandList *>(lists[i].pDrvPrivate);
        if (!list || list->device != queue->device) {
            ReportRejectedQueueError(handle, E_INVALIDARG);
            return;
        }
    }
    auto *owner = static_cast<AGX_D3D12_OWNER *>(queue->device->owner);
    const int wait_profile = AdmissionUmdWaitExecuteBegin();
    {
        AgxUmdWaitScope lock_timing(AgxWaitOwnerLock);
        AgxD3d12OwnerLock(owner);
    }
    AgxD3d12OwnerMeasureHeapStaging(owner, TRUE);
    AgxD3d12OwnerStageUploads(owner);
    const HRESULT replay_status = ReplayAndSubmit(queue, count, lists);
    AgxD3d12OwnerMeasureHeapStaging(owner, FALSE);
    AgxD3d12OwnerUnlock(owner);
    if (wait_profile) AdmissionUmdWaitExecuteEnd(replay_status);
#else
    ReplayAndSubmit(queue, count, lists);
#endif
}'''


def strip_diag(text):
    """The source as the compiler sees it without the define: every #if whose condition needs DEFINE (only && chains)
    is false; its #else branch is kept. Other preprocessor lines are kept verbatim."""
    out, stack = [], []  # stack entries: (diag_if, in_else)
    for line in text.splitlines(keepends=True):
        s = line.strip()
        if s.startswith('#if'):
            diag = DEFINE in s
            if diag and '||' in s:
                raise AssertionError('unsupported diag condition: ' + s)
            stack.append([diag, False])
            if diag:
                continue
        elif s.startswith('#elif') and stack and stack[-1][0]:
            raise AssertionError('unsupported #elif in a diag block')
        elif s.startswith('#else') and stack and stack[-1][0]:
            stack[-1][1] = True
            continue
        elif s.startswith('#endif') and stack:
            diag, _ = stack.pop()
            if diag:
                continue
        if any(d and not e for d, e in stack):
            continue
        out.append(line)
    assert not stack
    return ''.join(out)


def body(text, name):
    start = text.index(name)
    while text.index(';', start) < text.index('{', start):  # skip forward declarations
        start = text.index(name, start + 1)
    brace = text.index('{', start)
    depth, end = 1, brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}')
        end += 1
    return text[start:end]


class ProductionUnchanged(unittest.TestCase):
    src = DDI.read_text()

    def test_stripper_keeps_else_branches(self):
        sample = '#if defined(A) && defined(%s)\nx\n#else\ny\n#endif\n#ifdef B\nz\n#endif\n' % DEFINE
        self.assertEqual(strip_diag(sample), 'y\n#ifdef B\nz\n#endif\n')

    def test_immediate_execute_path_pinned(self):
        self.assertEqual(body(strip_diag(self.src), 'static VOID APIENTRY ExecuteCommandLists('), IMMEDIATE_EXECUTE)

    def test_no_c2_or_present_receipt_outside_the_define(self):
        stripped = strip_diag(self.src)
        for token in ('C2Admit', 'C2Start', 'C2Stop', 'C2PresentGate', 'c2_submit_context', 'agx_c2_', 'AgxC2',
                      'measure-d3d12-c2-', 'measure-d3d12-present-path', 'measure-d3d12-present-config',
                      'measure-d3d12-present-release', 'present_live', 'present_counted', 'agx_d3d12_c2_gate.h',
                      'INGRESS_PROBE', 'ingress'):
            self.assertNotIn(token, stripped, token)

    @unittest.skipUnless(shutil.which('git'), 'no git')
    def test_reduces_to_the_standing_source(self):
        base = subprocess.run(['git', '-C', str(ROOT), 'show', BASE + ':drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'],
                              capture_output=True, text=True)
        if base.returncode:
            self.skipTest('standing commit not in this clone')
        self.assertEqual(strip_diag(self.src), base.stdout)


class HotPath(unittest.TestCase):
    src = DDI.read_text()

    def test_execute_gate_before_the_owner_lock(self):
        ecl = body(self.src, 'static VOID APIENTRY ExecuteCommandLists(')
        gate = ecl.index('C2Admit(queue, AGX_C2_KIND_EXECUTE, count, lists, nullptr, &c2_status) != AGX_C2_ADMIT_IMMEDIATE) return;')
        self.assertLess(ecl.index('ReportRejectedQueueError(handle, E_INVALIDARG);'), gate)
        self.assertLess(gate, ecl.index('AgxD3d12OwnerLock(owner);'))
        self.assertIn('if (queue->c2) {', ecl)

    def test_one_signal_one_read_no_poll(self):
        admit = body(self.src, 'static int C2Admit(')
        self.assertEqual(admit.count('C2SignalIngress(queue, &signalled)'), 1)
        self.assertEqual(admit.count('*queue->ingress.value[1]'), 1)
        self.assertLess(admit.index('*queue->ingress.value[1]'), admit.index('AcquireSRWLockExclusive(&c2->lock)'))
        self.assertNotRegex(admit, r'\bfor \(;;\)|\bwhile \(|Sleep\(|YieldProcessor|WaitForSingleObject|WaitForMultipleObjects')
        self.assertIn('wait.hAsyncEvent = event;', admit)
        sig = body(self.src, 'static UINT64 C2SignalIngress(')
        self.assertIn('signal.hContext = queue->ingress.second;', sig)
        self.assertNotIn('queue->context', sig)
        self.assertEqual(sig.count('pfnSignalSynchronizationObjectFromGpuCb(device->runtime.handle, &signal)'), 1)

    def test_immediate_admit_returns_before_any_deferral_work(self):
        admit = body(self.src, 'static int C2Admit(')
        early = admit.index('if (admit == AGX_C2_ADMIT_IMMEDIATE) {')
        for later in ('CreateEventW', 'C2SnapshotLists', 'agx_c2_push', 'AgxD3d12QueueWaitForOwner'):
            self.assertLess(early, admit.index(later), later)

    def test_egress_wait_on_the_queue_context_after_the_push(self):
        admit = body(self.src, 'static int C2Admit(')
        push = admit.index('agx_c2_push(&c2->gate, &e)')
        wait = admit.index('AgxD3d12QueueWaitForOwner(device->kernel, device->runtime.handle, queue->context,\n'
                           '                                                     c2->egress_fence, e.egress)')
        self.assertLess(push, wait)
        self.assertLess(wait, admit.index('SetEvent(c2->wake);', wait))

    def test_lock_never_held_across_waits_or_callbacks(self):
        for name in ('static int C2Admit(', 'static DWORD WINAPI C2Worker('):
            text = body(self.src, name)
            for held in re.findall(r'AcquireSRWLockExclusive\(&c2->lock\);(.*?)ReleaseSRWLockExclusive\(&c2->lock\);',
                                   text, re.S):
                self.assertNotRegex(held, r'pfn|Wait|C2Replay|C2Drop|AdmissionUmdDiagnostic|HeapAlloc|Sleep', name)


class Worker(unittest.TestCase):
    src = DDI.read_text()

    def test_replay_uses_the_immediate_sequence(self):
        replay = body(self.src, 'static HRESULT C2Replay(')
        seq = ['AdmissionUmdWaitExecuteBegin()', 'AgxD3d12OwnerLock(owner);',
               'queue->c2_submit_context = queue->c2->egress_context;', 'AgxD3d12OwnerMeasureHeapStaging(owner, TRUE);',
               'AgxD3d12OwnerStageUploads(owner);', 'ReplayAndSubmit(queue, lists->count, lists->handle)',
               'AgxD3d12OwnerMeasureHeapStaging(owner, FALSE);', 'queue->c2_submit_context = nullptr;',
               'AgxD3d12OwnerUnlock(owner);']
        at = [replay.index(s) for s in seq]
        self.assertEqual(at, sorted(at))
        ras = body(self.src, 'static HRESULT ReplayAndSubmit(')
        self.assertIn('AgxD3d12OwnerSubmitForQueue(owner, queue->c2_submit_context ? queue->c2_submit_context : queue->context)', ras)

    def test_egress_only_after_its_replay(self):
        wk = body(self.src, 'static DWORD WINAPI C2Worker(')
        replay = wk.index('const HRESULT hr = C2Replay(queue, head);')
        egress = wk.index('C2SignalEgressGpu(queue, head.egress)')
        self.assertLess(replay, egress)
        self.assertLess(egress, wk.index('agx_c2_replayed(&c2->gate'))
        self.assertIn('signal.hContext = queue->c2->egress_context;', body(self.src, 'static HRESULT C2SignalEgressGpu('))

    def test_stop_checked_before_every_step_and_drain_never_replays(self):
        wk = body(self.src, 'static DWORD WINAPI C2Worker(')
        loop = wk.index('for (;;) {')
        self.assertLess(wk.index('WaitForSingleObject(c2->stop, 0) == WAIT_OBJECT_0', loop), wk.index('agx_c2_step(', loop))
        drain = wk[wk.index('/* STOPPED'):]
        self.assertNotIn('C2Replay', drain)
        self.assertIn('C2Drop(queue, dropped, kC2FailShutdownDrop', drain)
        self.assertIn('INFINITE', wk)  # waits are event-driven, never a timeout poll
        self.assertIn('c2->stop, c2->wake', wk)  # every wait includes stop

    def test_egress_context_is_a_device_context(self):
        start = body(self.src, 'static void C2Start(')
        self.assertIn('k->pfnCreateContextVirtualCb(device->runtime.handle, &egress)', start)
        self.assertNotIn('hRTCommandQueue', start)

    def test_destroy_order(self):
        destroy = body(self.src, 'static void IngressProbeDestroy(')
        self.assertLess(destroy.index('C2Stop(device, queue);'), destroy.index('AgxD3d12IngressProbeDestroyFences('))
        stop = body(self.src, 'static void C2Stop(')
        self.assertLess(stop.index('SetEvent(c2->stop);'), stop.index('WaitForSingleObject(c2->worker, INFINITE);'))
        self.assertLess(stop.index('WaitForSingleObject(c2->worker, INFINITE);'), stop.index('pfnDestroySynchronizationObjectCb'))

    def test_snapshot_is_a_deep_copy(self):
        snap = body(self.src, 'static AgxD3d12C2Lists *C2SnapshotLists(')
        for pin in ('sizeof(AgxD3d12Command)', 'sizeof(AgxD3d12IndirectState)', 'sizeof(AgxD3d12JobBarrierRecord)',
                    'to->replay = 1;', 'to->bundle = nullptr;', 'C2FreeLists(snapshot);'):
            self.assertIn(pin, snap)
        self.assertIn('C2SnapshotLists(count, lists)', body(self.src, 'static int C2Admit('))

    def test_fail_closed_paths(self):
        admit = body(self.src, 'static int C2Admit(')
        self.assertIn('AGX_C2_ENTRY_ARM_FAILED; /* replayed when it is the head', admit)
        self.assertIn('C2Fail(kC2FailSnapshot', admit)
        self.assertIn('C2Fail(kC2FailFifo', admit)
        self.assertIn('C2Fail(kC2FailRejectedRemoved', admit)
        wk = body(self.src, 'static DWORD WINAPI C2Worker(')
        self.assertIn('C2Drop(queue, dropped, kC2FailRemovedDrop', wk)
        self.assertIn('C2Fail(kC2FailArmReplay', wk)
        self.assertIn('C2SignalEgressCpu(queue, head.egress)', wk)  # a failed replay never leaves the queue blocked
        drop = body(self.src, 'static void C2Drop(')
        self.assertIn('C2SignalEgressCpu(queue, e.egress)', drop)

    def test_no_large_objects_on_the_stack(self):
        # replay frames are limited (STACK_FRAMES <= 16384): the gate and list copies live on the heap
        for name in ('static int C2Admit(', 'static DWORD WINAPI C2Worker(', 'static HRESULT C2Replay(',
                     'static void C2Start(', 'static void C2Stop(', 'static AgxD3d12C2Lists *C2SnapshotLists('):
            text = body(self.src, name)
            self.assertNotRegex(text, r'\bAgxC2Gate \w+;|\bAgxD3d12CommandList \w+;|\bAgxD3d12C2Queue \w+;', name)


class Present(unittest.TestCase):
    src = DDI.read_text()

    def test_present_work_queues_behind_deferred_executes(self):
        present = body(self.src, 'static VOID APIENTRY Present(')
        self.assertLess(present.index('C2PresentGate(queue, source, &hr, &allocation, &c2_path)'),
                        present.index('AgxD3d12OwnerPreparePresent(owner, source->heap->presentation, &allocation)'))
        gate = body(self.src, 'static bool C2PresentGate(')
        self.assertIn('*allocation = source->heap->allocation;', gate)
        replay = body(self.src, 'static HRESULT C2Replay(')
        self.assertLess(replay.index('AgxD3d12OwnerPreparePresent(owner, e.payload, &allocation)'),
                        replay.index('AgxD3d12OwnerSubmitForQueue(owner, queue->c2->egress_context)'))

    def test_present_receipts(self):
        present = body(self.src, 'static VOID APIENTRY Present(')
        receipt = present.index('AdmissionUmdDiagnostic("measure-d3d12-present", reason ? hr : S_OK, receipt, 9);')
        path = present.index('PresentPathReceipt(queue, source, arg, c2_path);')
        self.assertLess(receipt, path)
        self.assertNotIn('AdmissionUmdDiagnostic', present[receipt + 10:path])  # pairs 1:1 with measure-d3d12-present
        pr = body(self.src, 'static void PresentPathReceipt(')
        for field in ('arg->VidPnSourceID', 'arg->DirtyRects', 'arg->OptimizeForComposition', 'arg->DstSubResourceIndex',
                      'arg->PrivateDriverDataSize', 'c2_path', 'queue->present_source'):
            self.assertIn(field, pr)
        self.assertNotIn('queue->c2', pr)  # emitted with the switch off too
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-present-config", hr, config, 11);', self.src)
        release = body(self.src, 'static void ReleaseHeap(')
        self.assertIn('if (heap->present_counted)', release)


if __name__ == '__main__':
    unittest.main()
