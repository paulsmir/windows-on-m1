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
FIXTURE_HEAD = r'''
#include <cassert>
#include <initializer_list>
using HRESULT=int; using UINT=unsigned; using BOOL=int;
#define TRUE 1
#define FALSE 0
#define FAILED(h) ((h)<0)
#define E_FAIL -1
#define E_OUTOFMEMORY -2
#define DXGI_ERROR_DEVICE_HUNG -3
#define DXGI_ERROR_DRIVER_INTERNAL_ERROR -5
struct CRITICAL_SECTION { int held; };
static void EnterCriticalSection(CRITICAL_SECTION *c) { ++c->held; }
static void LeaveCriticalSection(CRITICAL_SECTION *c) { assert(c->held > 0); --c->held; }
struct pipe_context { int any_faults; };
static int AgxWin32AsahiContextFaulted(pipe_context *c) { return !c || c->any_faults; }
struct AGX_D3D12_OWNER {
 struct {HRESULT GpuvaFailure;BOOL DrawTerminal;BOOL CreateRefusalSticky;} Runtime;
 pipe_context *Context; CRITICAL_SECTION Lock; UINT LockDepth; UINT FaultCause;
};
'''
FIXTURE_TAIL = r'''
// the screen layer's rule (executed in test_umd_cpu_pool_allocation and
// test_umd_memory_refusal): a clean refusal sets the indication, a success
// leaves it as it is
static void create(AGX_D3D12_OWNER *o, bool refused) { if (refused) o->Runtime.CreateRefusalSticky = TRUE; }
'''
GPUVA_MAIN = r'''
int main() {
 pipe_context pipe={};
 AGX_D3D12_OWNER o={};o.Context=&pipe;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 o.Runtime.GpuvaFailure=E_OUTOFMEMORY;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==E_OUTOFMEMORY);
 o.Runtime.GpuvaFailure=-4; // already removed: never mask as OOM
 assert(owner_failure(&o,E_OUTOFMEMORY)==-4);
 o.Runtime.GpuvaFailure=E_OUTOFMEMORY;o.Runtime.DrawTerminal=TRUE;
 assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
 // (5) a faulted context after a creation refusal: the GPUVA causes still
 // keep their mapping exactly, for every fallback
 o={};o.Context=&pipe;pipe.any_faults=1;
 owner_lock_enter(&o);create(&o,true);
 for (HRESULT fallback : {DXGI_ERROR_DEVICE_HUNG, E_FAIL}) {
  o.Runtime.GpuvaFailure=E_OUTOFMEMORY;o.Runtime.DrawTerminal=TRUE;
  assert(owner_failure(&o,fallback)==DXGI_ERROR_DEVICE_HUNG);
  o.Runtime.DrawTerminal=FALSE;
  assert(owner_failure(&o,fallback)==E_OUTOFMEMORY);
  o.Runtime.GpuvaFailure=-4;
  assert(owner_failure(&o,fallback)==-4);
 }
 owner_lock_leave(&o);
}
'''
CAUSE_MAIN = r'''
int main() {
 // (1) EXP2733 A2: refusal, two successful creations, fault -> internal error
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);
  create(&o,true);create(&o,false);create(&o,false);
  pipe.any_faults=1; // the draw guard marks the context
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DRIVER_INTERNAL_ERROR);
  owner_lock_leave(&o);
  assert(o.FaultCause==AGX_D3D12_FAULT_CAUSE_CREATION_REFUSAL);
  // (2) the present blit's flush, in a later entry: the same truthful reason
  owner_lock_enter(&o);
  assert(owner_failure(&o,E_FAIL)==DXGI_ERROR_DRIVER_INTERNAL_ERROR);
  assert(owner_failure(&o,-7)==DXGI_ERROR_DRIVER_INTERNAL_ERROR);
  owner_lock_leave(&o);
  assert(o.Lock.held==0 && o.LockDepth==0);
 }
 // (2) the present flush is the first owner_failure caller after the fault:
 // the cause is captured at the outermost leave of the faulting entry
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);owner_lock_enter(&o); // nested (replay scope)
  create(&o,true);create(&o,false);pipe.any_faults=1;
  owner_lock_leave(&o);
  owner_lock_leave(&o);
  owner_lock_enter(&o);
  assert(owner_failure(&o,E_FAIL)==DXGI_ERROR_DRIVER_INTERNAL_ERROR);
  owner_lock_leave(&o);
 }
 // (3) a fault with no refusal in the entry -> fallback for both codes, and
 // a refusal after the fault cannot rewrite the recorded cause
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);create(&o,false);pipe.any_faults=1;
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
  assert(owner_failure(&o,E_FAIL)==E_FAIL);
  create(&o,true);
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
  owner_lock_leave(&o);
  owner_lock_enter(&o);create(&o,true);
  assert(owner_failure(&o,E_FAIL)==E_FAIL);
  owner_lock_leave(&o);
 }
 // (4) a refusal in an earlier outermost entry that ended healthy, the
 // fault in a later entry -> fallback
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);create(&o,true);owner_lock_leave(&o);
  owner_lock_enter(&o);create(&o,false);pipe.any_faults=1;
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
  assert(owner_failure(&o,E_FAIL)==E_FAIL);
  owner_lock_leave(&o);
 }
 // a context that is not faulted keeps the fallback even after a refusal
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);create(&o,true);
  assert(owner_failure(&o,E_FAIL)==E_FAIL);
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
  owner_lock_leave(&o);
 }
 // (6) something was retained (DrawTerminal): completion is uncertain,
 // never relabelled
 {
  pipe_context pipe={};AGX_D3D12_OWNER o={};o.Context=&pipe;
  owner_lock_enter(&o);create(&o,true);o.Runtime.DrawTerminal=TRUE;pipe.any_faults=1;
  assert(owner_failure(&o,DXGI_ERROR_DEVICE_HUNG)==DXGI_ERROR_DEVICE_HUNG);
  assert(owner_failure(&o,E_FAIL)==E_FAIL);
  owner_lock_leave(&o);
 }
}
'''
class PressureError(unittest.TestCase):
    def _run(self, code):
        with tempfile.TemporaryDirectory() as td:
            p=Path(td);(p/'t.cpp').write_text(code)
            r=subprocess.run(['clang++','-std=c++17','-Wall','-Wextra','-Werror','-fsanitize=address,undefined',
                              str(p/'t.cpp'),'-o',str(p/'t')],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)
            r=subprocess.run([str(p/'t')],capture_output=True,text=True)
            self.assertEqual(r.returncode,0,r.stderr)

    def _fixture(self):
        """The real owner_note_fault, owner_lock_enter/leave and owner_failure
        of agx_d3d12_windows.cpp, compiled on the host with stubs for the lock
        and the Asahi fault flag."""
        import re
        s=SOURCE.read_text()
        defines=''.join(m.group(0)+'\n' for m in re.finditer(r'^#define AGX_D3D12_FAULT_CAUSE_\w+ \d+u.*$',s,re.M))
        return FIXTURE_HEAD + defines + function(s,'owner_note_fault') + function(s,'owner_lock_enter') + \
            function(s,'owner_lock_leave') + function(s,'owner_failure') + FIXTURE_TAIL

    def test_owner_keeps_failure_cause_and_uncertainty(self):
        """Behavioural: the GPUVA cause mappings of owner_failure are exactly
        as before R3/R3b, faulted context or not, refusal cause or not."""
        self._run(self._fixture()+GPUVA_MAIN)

    def test_fault_cause_names_creation_refusal(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Behavioural (R3b, EXP2733 A2): a clean out-of-memory creation refusal
        followed by successful creations and then the context fault, in one
        outermost owner entry, is reported as DRIVER_INTERNAL_ERROR by every
        owner_failure caller (DEVICE_HUNG fault checks and the E_FAIL present
        flush); a fault without a refusal, a refusal from an earlier healthy
        entry, and a retained handle (DrawTerminal) keep the fallback; the
        cause is written once and never changes afterwards.
        """
        self._run(self._fixture()+CAUSE_MAIN)

    def test_creation_refusal_sticky_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it asserts on the
        text of the screen and the owner, so it catches a deleted or moved
        line, not a wrong behaviour. The behaviour is executed in
        test_umd_memory_refusal, test_umd_cpu_pool_allocation,
        test_d3d12_cross_context_wait and test_fault_cause_names_creation_refusal.
        R3b wiring: only a clean E_OUTOFMEMORY refusal with no handle retained
        sets the sticky indication and no creation outcome clears it; the
        outermost owner entry clears it while the context is not faulted; a
        submission that merely failed to retire is still a hang; the old
        last-outcome latch and its DEVICE_HUNG-only relabel are gone.
        """
        screen=(ROOT/'drivers/apple-agx/render-admission/umd/src/umd_win32_screen.c').read_text()
        self.assertIn("""    if (failure == E_OUTOFMEMORY && !owned[0] && !owned[1])
      device->CreateRefusalSticky = TRUE;
    device->LastScreenError = failure;""",screen)
        self.assertEqual(screen.count('CreateRefusalSticky ='),1)
        self.assertNotIn('CreateRefusalLatched',screen)
        s=SOURCE.read_text()
        self.assertNotIn('CreateRefusalLatched',s)
        enter=function(s,'owner_lock_enter')
        self.assertIn('owner->LockDepth++ == 0u',enter)
        self.assertIn('else owner->Runtime.CreateRefusalSticky = FALSE;',enter)
        self.assertNotIn('EnterCriticalSection(&owner->Lock)',s.replace(enter,''))
        submit=function(s,'submit_owner')
        self.assertIn('if (!context_fault) owner->Runtime.CreateRefusalSticky = FALSE;',submit)
        self.assertLess(submit.index('if (!context_fault) owner->Runtime.CreateRefusalSticky = FALSE;'),
                        submit.index('? S_OK : owner_failure(owner, DXGI_ERROR_DEVICE_HUNG);'))
        # the owner's only writers of the indication; the cause has one writer
        self.assertEqual(s.count('CreateRefusalSticky = '),2)
        self.assertEqual(s.count('owner->FaultCause = '),1)
        failure=function(s,'owner_failure')
        self.assertNotIn('fallback == DXGI_ERROR_DEVICE_HUNG',failure)
        self.assertIn('Accepted\n * residual: a clean refusal that Mesa tolerated or that was retried',s)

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
