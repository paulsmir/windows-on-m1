"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A refused residency/native-backing request is currently converted to DEVICE_HUNG
by the D3D12 owner. Preserve the actual callback error, without calling accepted
but uncertain work recoverable OOM. No claim about runtime per-DDI OOM policy.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from test_umd_persistent_residency import function
ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
class PressureError(unittest.TestCase):
    def test_owner_keeps_failure_cause_and_uncertainty(self):
        fn = function(SOURCE.read_text(), 'owner_failure')
        code = r'''
#include <cassert>
using HRESULT=int;
#define FAILED(h) ((h)<0)
#define E_OUTOFMEMORY -2
#define DXGI_ERROR_DEVICE_HUNG -3
#define DXGI_ERROR_DRIVER_INTERNAL_ERROR -5
struct AGX_D3D12_OWNER { struct {HRESULT GpuvaFailure;bool DrawTerminal;int CreateRefusalLatched;} Runtime; };
''' + fn + r'''
int main() {
 AGX_D3D12_OWNER o={};
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 o.Runtime.GpuvaFailure=E_OUTOFMEMORY;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==E_OUTOFMEMORY);
 o.Runtime.GpuvaFailure=-4; // already removed: never mask as OOM
 assert(owner_failure(&o,E_OUTOFMEMORY)==-4);
 o.Runtime.GpuvaFailure=E_OUTOFMEMORY;o.Runtime.DrawTerminal=true;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 // R3 (EXP2719): a faulted context whose cause is a clean out-of-memory
 // creation refusal is a driver failure, never the application's hang.
 o={};o.Runtime.CreateRefusalLatched=1;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DRIVER_INTERNAL_ERROR);
 // only the context-fault fallback is relabelled (present flush keeps E_FAIL)
 assert(owner_failure(&o,-6)==-6);
 // something was retained: completion is uncertain, the old code stands
 o.Runtime.DrawTerminal=true;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 // the GPUVA causes keep their mapping exactly, latch or not
 o.Runtime.GpuvaFailure=E_OUTOFMEMORY;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 o.Runtime.DrawTerminal=false;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==E_OUTOFMEMORY);
 o.Runtime.GpuvaFailure=-4;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==-4);
 // no latch, no cause: the fallback, as before
 o={};
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
}
'''
        with tempfile.TemporaryDirectory() as td:
            p=Path(td);(p/'t.cpp').write_text(code)
            r=subprocess.run(['clang++','-std=c++17','-fsanitize=address,undefined',str(p/'t.cpp'),'-o',str(p/'t')],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)
            r=subprocess.run([str(p/'t')],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)
    def test_creation_refusal_latch_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it asserts on the
        text of the screen and the owner, so it catches a deleted or moved
        line, not a wrong behaviour. The latch's behaviour is executed in
        test_umd_memory_refusal, test_umd_cpu_pool_allocation,
        test_d3d12_cross_context_wait and
        test_owner_keeps_failure_cause_and_uncertainty.
        R3 wiring: the latch names the LAST creation outcome only (clean E_OUTOFMEMORY
        with no handle retained), a later successful creation clears it, the
        outermost owner entry clears it while the context is not faulted (a
        refusal the application already handled must not relabel a later
        unrelated fault), and a submission that merely failed to retire is
        still a hang.
        """
        screen=(ROOT/'drivers/apple-agx/render-admission/umd/src/umd_win32_screen.c').read_text()
        # executed by test_umd_memory_refusal / test_umd_cpu_pool_allocation
        self.assertIn("""    device->CreateRefusalLatched =
        failure == E_OUTOFMEMORY && !owned[0] && !owned[1];
    device->LastScreenError = failure;""",screen)
        self.assertIn("""  device->CreateRefusalLatched = FALSE; /* R3: the last creation succeeded */
  device->LastScreenError = S_OK;
  *Token = token;""",screen)
        self.assertEqual(screen.count('CreateRefusalLatched'),2)
        s=SOURCE.read_text()
        enter=function(s,'owner_lock_enter')
        self.assertIn('owner->LockDepth++ == 0u',enter)
        self.assertIn('!AgxWin32AsahiContextFaulted(owner->Context)',enter)
        self.assertIn('owner->Runtime.CreateRefusalLatched = FALSE;',enter)
        self.assertNotIn('EnterCriticalSection(&owner->Lock)',s.replace(enter,''))
        submit=function(s,'submit_owner')
        self.assertIn('if (!context_fault) owner->Runtime.CreateRefusalLatched = FALSE;',submit)
        self.assertLess(submit.index('if (!context_fault) owner->Runtime.CreateRefusalLatched = FALSE;'),
                        submit.index('? S_OK : owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);'))
        # every other writer of the latch is the screen layer
        self.assertEqual(s.count('CreateRefusalLatched = '),2)
    def test_no_asynchronous_fault_setter_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it scans source text.
        D5 (cross-review of R3): the latch rule at owner_lock_enter is only
        right if nothing marks the owner's Asahi context faulted between two
        owner calls. That holds while (a) every owner entry point that
        touches the context or the screen runtime takes the owner lock (only
        creation and destruction do not), (b) the fault flag is written only
        by pipe-context code that runs in the caller's thread, and (c) the
        D3D12 DDI, the winsys, the UMD screen and the Mesa projections start
        no thread. A new unlocked entry point or a worker thread must fail
        here and re-open the residual comment at owner_lock_enter.
        """
        import re
        agx = ROOT / 'drivers/apple-agx'
        s = SOURCE.read_text()
        unlocked = []
        for m in re.finditer(r'^extern "C" [^\n;]*?\([^;{]*\)\s*\{', s, re.M | re.S):
            end, depth = m.end(), 1
            while depth:
                depth += (s[end] == '{') - (s[end] == '}')
                end += 1
            body = s[m.end():end]
            if ('Context' in body or 'Runtime.' in body) and 'OwnerLock lock(' not in body \
                    and 'owner_lock_enter(' not in body:
                unlocked.append(re.search(r'(\w+)\s*\(', m.group(0)[len('extern "C" '):]).group(1))
        self.assertEqual(unlocked, ['AgxD3d12OwnerDestroy', 'AgxD3d12OwnerCreate'])
        threads = re.compile(r'CreateThread\(|_beginthread|QueueUserWorkItem|CreateThreadpool|'
                             r'TrySubmitThreadpool|std::thread [a-z_]+[({;]|std::jthread|'
                             r'thrd_create|util_queue_init|u_thread_create')
        started = [str(path.relative_to(agx))
                   for folder in ('d3d12', 'mesa/winsys', 'mesa/scripts', 'render-admission/umd/src')
                   for path in sorted((agx / folder).rglob('*'))
                   if path.suffix in ('.c', '.cpp', '.h', '.py', '.cl') and '/tests/' not in str(path)
                   and threads.search(path.read_text(errors='replace'))]
        self.assertEqual(started, [])
        # the one funnel of the winsys, and its two direct writers
        writers = {}
        for path in sorted((agx / 'mesa/winsys').glob('*')):
            if path.suffix in ('.c', '.cpp', '.h') and not path.name.endswith('_test.c'):
                count = len(re.findall(r'any_faults\s*=\s*true', path.read_text(errors='replace')))
                if count:
                    writers[path.name] = count
        self.assertEqual(writers, {'agx_win32_asahi_scene.c': 2, 'agx_win32_gpuva_batch.c': 1})
        comment = s[s.index('/* R3 (EXP2719): every acquisition of the owner lock.'):
                    s.index('static void owner_lock_enter(')]
        self.assertIn('D5: no asynchronous fault setter exists', comment)

    def test_fault_consumers_do_not_invent_hang(self):
        s=SOURCE.read_text()
        self.assertNotIn('if (AgxWin32AsahiContextFaulted(pipe)) return DXGI_ERROR_DEVICE_HUNG;',s)
        self.assertIn('? S_OK : owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);',s)
