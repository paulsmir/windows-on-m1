"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A runtime queue signal must not overtake owner work. Exercise the production
callback helper and submit body with a controlled WDK boundary, including
errors, full-width values and CPU retirement fallback.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_queue_sync.h'


class CrossContextWait(unittest.TestCase):
    def test_callback_protocol(self):
        self.assertTrue(HEADER.exists(), 'cross-context completion bridge is missing')
        source = r'''
#include <cassert>
#include <cstdint>
#include <vector>
#include <cstring>
using UINT = unsigned; using UINT64 = uint64_t;
using HANDLE = void *; using D3DKMT_HANDLE = unsigned; using HRESULT = int32_t;
constexpr HRESULT S_OK=0, S_FALSE=1, E_FAIL=-1;
struct D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU {
 HANDLE hContext; UINT ObjectCount; const D3DKMT_HANDLE *ObjectHandleArray;
 const UINT64 *MonitoredFenceValueArray;
};
struct D3DDDI_DEVICECALLBACKS {
 HRESULT (*pfnWaitForSynchronizationObjectFromGpuCb)(HANDLE,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU*);
};
static HANDLE device=(HANDLE)1, context=(HANDLE)3;
static unsigned calls;
static UINT64 value; static unsigned object;
static HRESULT result=S_OK;
static HRESULT gpu(HANDLE h,const D3DDDICB_WAITFORSYNCHRONIZATIONOBJECTFROMGPU *p) {
 assert(h==device && p->ObjectCount==1 && p->hContext==context);
 value=*p->MonitoredFenceValueArray;object=*p->ObjectHandleArray;++calls;return result;
}
#include "agx_d3d12_queue_sync.h"
int main() {
 // Comparing only low words or treating the removal sentinel as completion
 // would release application Signal early. Zero is not an accepted fence.
 assert(!AgxD3d12OwnerFenceComplete(0,0));
 assert(!AgxD3d12OwnerFenceComplete(UINT64_MAX,1));
 assert(!AgxD3d12OwnerFenceComplete(UINT64_MAX,UINT64_MAX));
 assert(!AgxD3d12OwnerFenceComplete(2,0x100000001ull));
 assert(!AgxD3d12OwnerFenceComplete(0x100000000ull,0x100000001ull));
 assert(AgxD3d12OwnerFenceComplete(0x100000001ull,0x100000001ull));
 assert(AgxD3d12OwnerFenceComplete(0x8000000000000000ull,0x7fffffffffffffffull));
 D3DDDI_DEVICECALLBACKS k={gpu},missing={};
 assert(AgxD3d12QueueWaitForOwner(&k,device,context,99,0x100000002ull)==S_OK);
 assert(calls==1 && object==99 && value==0x100000002ull);
 assert(AgxD3d12QueueWaitForOwner(&k,device,context,99,UINT64_MAX)==S_OK && value==UINT64_MAX);
 assert(AgxD3d12QueueWaitForOwner(&k,device,context,99,1)==S_OK && value==1);
 // No private increment/wrap or global dedup: every queue waits on the supplied fence.
 assert(calls==3);
 assert(AgxD3d12QueueWaitForOwner(&k,device,context,99,0)==S_FALSE && calls==3);
 assert(AgxD3d12QueueWaitForOwner(&k,device,context,0,3)==S_FALSE && calls==3);
 assert(AgxD3d12QueueWaitForOwner(&missing,device,context,99,3)==S_FALSE && calls==3);
 assert(AgxD3d12QueueWaitForOwner(nullptr,device,context,99,3)==S_FALSE && calls==3);
 assert(AgxD3d12QueueWaitForOwner(&k,device,nullptr,99,3)==S_FALSE && calls==3);
 assert(AgxD3d12QueueWaitForOwner(&k,nullptr,context,99,3)==S_FALSE && calls==3);
 result=E_FAIL;assert(AgxD3d12QueueWaitForOwner(&k,device,context,99,3)==E_FAIL && calls==4);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(source)
            subprocess.run(['c++', '-std=c++17', '-include', str(ROOT/'tests/d3d12_wait_disabled_fixture.h'), '-Wall', '-Wextra', '-Werror',
                            '-I', str(HEADER.parent), str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)

    def test_windows_targets(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        The proof must compile with real WDK callback types and a 64-bit atomic
        cache load on x86 as well as x64/ARM64, without writing the OS mapping.
        """
        sdk = ROOT / '.local/reference/winsdk26100'
        if not (sdk / 'msvc/vcruntime.h').exists():
            self.skipTest('pinned SDK/MSVC headers absent')
        source = r'''#include <windows.h>
typedef _Return_type_success_(return >= 0) LONG NTSTATUS;
#include <d3d10umddi.h>
#include "agx_d3d12_queue_sync.h"
HRESULT check(const D3DDDI_DEVICECALLBACKS *k, HANDLE d, HANDLE c,
              D3DKMT_HANDLE object, UINT64 fence, volatile LONG64 *cache) {
    const UINT64 completed = static_cast<UINT64>(InterlockedCompareExchange64(cache, 0, 0));
    return AgxD3d12OwnerFenceComplete(completed, fence) ? S_OK
        : AgxD3d12QueueWaitForOwner(k, d, c, object, fence);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'check.cpp'
            path.write_text(source)
            for target in ('i686', 'x86_64', 'aarch64'):
                command = ['clang++', '-target', target + '-pc-windows-msvc',
                           '-std=c++17', '-fms-extensions', '-fms-compatibility',
                           '-fsyntax-only', '-Wno-ignored-attributes',
                           '-Wno-ignored-pragma-intrinsic', '-Wno-nonportable-include-path',
                           '-Wno-pragma-pack', '-I', str(HEADER.parent)]
                for sub in ('um', 'shared', 'ucrt', 'msvc'):
                    command += ['-I', str(sdk / sub)]
                result = subprocess.run(command + [str(path)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, target + result.stdout + result.stderr)

    def test_wait_uses_the_signalled_completion_timeline(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        A queue must wait on the accepted render fence after staging downloads,
        not a receipt counter or the pre-download internal fence.
        """
        from test_d3d12_native_owner import body
        path = ROOT / 'drivers/apple-agx/render-admission/umd/src/umd_gpuva_windows.c'
        source = path.read_text()
        submit = body(source, 'static int submit(void *context,')
        self.assertLess(submit.index('pfnSubmitCommandCb('), submit.index('signal_render(device,internal)'))
        self.assertLess(submit.index('signal_render(device,internal)'), submit.index('finish_submission('))
        finish = body(source, 'static int finish_submission(')
        self.assertIn('*fence=internal;', finish)
        self.assertIn('*fence=internal+1;', finish)
        self.assertLess(finish.index('transfer_held(device,true)'), finish.index('signal_render(device,internal+1)'))
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        submit = body(owner, 'static HRESULT submit_owner(')
        self.assertIn('AgxWin32AsahiContextNewestFence(owner->Context)', submit)
        self.assertNotIn('ReportedFence +', submit)

    def test_actual_submit_retire_decision(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        Execute's actual submit body must flush before arming the queue wait,
        skip retire only on a queued or proven-complete edge, and retire/report
        faults on every fallback. Removing the pending edge permits early Signal.
        """
        from test_d3d12_native_owner import body
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        function = body(owner, 'static HRESULT submit_owner(')
        source = r'''
#include <cassert>
#include <cstdint>
#include <vector>
#include <cstring>
using UINT64=uint64_t; using HRESULT=int; using UINT=unsigned; using HANDLE=void*; using LONGLONG=long long;
constexpr HRESULT S_OK=0,S_FALSE=1,E_FAIL=-1,E_INVALIDARG=-2,DXGI_ERROR_DEVICE_HUNG=-3;

// GPUVA cause propagation is exercised by test_d3d12_pressure_error.
template<class T> static HRESULT owner_failure(T *, HRESULT fallback) { return fallback; }
struct pipe_framebuffer_state {};
struct pipe_context {
 void (*set_framebuffer_state)(pipe_context*,pipe_framebuffer_state*);
 void (*set_vertex_buffers)(pipe_context*,unsigned,void*);
 void (*flush)(pipe_context*,void*,unsigned);
};
struct AGX_D3D12_OWNER {
 pipe_context *Context; unsigned PendingDraws,PendingCopies,PendingDispatches;
 bool DrawFramebufferValid; bool QueueWaitCompleted; unsigned TimedDraws,SlowDraws;
 LONGLONG TimeBind,TimeDrawVbo,TimeUnbind,TimeDrawVboIndirect,MaxDrawVbo;
 unsigned long long ReportedFence,CompletionCursor;
 LONGLONG DispatchTicks[4];unsigned TimedDispatches;
 void *Kernel,*RuntimeDevice;
 struct {unsigned RenderSyncObject; long long RenderCompletedFence;} Runtime;
};
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER*){} };
static void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER *, HRESULT) {} // receipt sink
static std::vector<int> calls;
static HRESULT wait_result=S_OK;
static int retired=1,faulted=0;
static unsigned long long newest=0x100000003ull;
static unsigned atomic_reads;
static long long InterlockedCompareExchange64(volatile long long *p,long long,long long){++atomic_reads;return *p;}
static LONGLONG qpc_now(){return 1;}
static UINT qpc_us(LONGLONG x){return (UINT)x;}
static void AdmissionUmdDiagnostic(const char*,HRESULT,const UINT*,UINT){}
template<class T> static void AdmissionUmdGpuCompletionDrain(T*,unsigned long long*){}
static void receipt(const char*,HRESULT,UINT,UINT,UINT){}
static unsigned long long AgxWin32AsahiContextNewestFence(pipe_context*){return newest;}
static int AgxWin32AsahiContextFaulted(pipe_context*){return faulted;}
static void AgxWin32AsahiContextCdmBarriers(pipe_context*,UINT out[4]){out[0]=out[1]=out[2]=out[3]=0;} // rc101 receipt
static void owner_access_set_receipt(void){} // ACCESS-SET receipt
static unsigned AgxWin32AsahiContextCdmJobs(pipe_context*,UINT out[13]){for(int i=0;i<13;++i)out[i]=0;return 0;} // BAR1 receipt
static unsigned AgxWin32AsahiContextCdmKinds(pipe_context*,UINT out[25]){for(int i=0;i<25;++i)out[i]=0;return 0;} // LAUNCH-KINDS receipt
static int AgxWin32AsahiContextRetire(pipe_context*,unsigned ms){assert(ms==5000);calls.push_back(3);return retired;}
static HRESULT AgxD3d12QueueWaitForOwner(void*,HANDLE device,HANDLE context,unsigned object,unsigned long long value){
 assert(device==(HANDLE)1 && context==(HANDLE)2 && object==7 && value==newest);
 calls.push_back(2);return wait_result;
}
static void flush(pipe_context*,void*,unsigned){calls.push_back(1);}
''' + body(HEADER.read_text(), 'static inline bool AgxD3d12OwnerFenceComplete(') + function + r'''
int main(){
 pipe_context pipe={nullptr,nullptr,flush};
 AGX_D3D12_OWNER owner={};owner.Context=&pipe;owner.RuntimeDevice=(HANDLE)1;owner.Runtime.RenderSyncObject=7;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK);
 assert((calls==std::vector<int>{1,2}) && owner.ReportedFence==newest);
 // A completed owner fence needs no outgoing queue packet. Pending work
 // must still gate application Signal, even on a different application queue.
 calls.clear();owner.QueueWaitCompleted=true;owner.Runtime.RenderCompletedFence=newest;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1}));
 assert(atomic_reads==1);
 calls.clear();owner.Runtime.RenderCompletedFence=newest-1;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,2}));
 calls.clear();owner.Runtime.RenderCompletedFence=-1;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,2}));
 calls.clear();owner.Runtime.RenderCompletedFence=newest;owner.QueueWaitCompleted=false;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,2}));
 calls.clear();wait_result=E_FAIL;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,2,3}));
 calls.clear();wait_result=S_FALSE;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,2,3}));
 calls.clear();wait_result=S_OK;owner.QueueWaitCompleted=true;
 assert(submit_owner(&owner,nullptr)==S_OK && (calls==std::vector<int>{1,3}));
 calls.clear();faulted=1;
 assert(submit_owner(&owner,(HANDLE)2)==DXGI_ERROR_DEVICE_HUNG && (calls==std::vector<int>{1,3}));
 calls.clear();faulted=0;owner.Runtime.RenderCompletedFence=0;wait_result=E_FAIL;retired=0;
 assert(submit_owner(&owner,(HANDLE)2)==DXGI_ERROR_DEVICE_HUNG && (calls==std::vector<int>{1,2,3}));
 assert(submit_owner(nullptr,(HANDLE)2)==E_INVALIDARG);
}
'''
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(source)
            subprocess.run(['c++', '-std=c++17', '-include', str(ROOT/'tests/d3d12_wait_disabled_fixture.h'), '-Wall', '-Wextra', '-Werror', '-ftrivial-auto-var-init=pattern', '-DAPPLE_AGX_GPUVA_WINSYS',
                            str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)
            # RenderSyncObject is absent from ADMISSION_UMD_DEVICE without
            # GPUVA winsys: compile the exact fallback with that field absent.
            fallback = source[:source.index('int main()')].replace(
                'struct {unsigned RenderSyncObject; long long RenderCompletedFence;} Runtime;', '') + r'''
int main() {
 pipe_context pipe={nullptr,nullptr,flush};
 AGX_D3D12_OWNER owner={};owner.Context=&pipe;wait_result=E_FAIL;
 assert(submit_owner(&owner,(HANDLE)2)==S_OK && (calls==std::vector<int>{1,3}));
}
'''
            (path / 'fallback.cpp').write_text(fallback)
            subprocess.run(['c++', '-std=c++17', '-include', str(ROOT/'tests/d3d12_wait_disabled_fixture.h'), '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                            str(path / 'fallback.cpp'), '-o', str(path / 'fallback')], check=True)
            subprocess.run([str(path / 'fallback')], check=True)

    def test_execute_and_retirement_integration(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        The outgoing queue context must reach the owner under its lock.
        The helper must not introduce a blocking ingress CPU wait.
        """
        from test_d3d12_native_owner import body
        ddi = (HEADER.parent / 'agx_d3d12_ddi.cpp').read_text()
        execute = body(ddi, 'static VOID APIENTRY ExecuteCommandLists(')
        self.assertNotIn('WaitForSingleObject', HEADER.read_text())
        self.assertNotIn('WaitForSynchronizationObjectFromCpu', HEADER.read_text())
        # C84: only a deferred replay names another context (test_d3d12_queue_ingress)
        self.assertIn('AgxD3d12OwnerSubmitForQueue(owner, wait_context ? wait_context : queue->context)', ddi)
        # EXP3289: the default without any variable is the GPU wait; only "0" turns it off
        self.assertRegex(ddi, r'enabled = !\(GetEnvironmentVariableA\("APPLE_AGX_D3D12_GPU_WAIT", option, '
                              r"sizeof\(option\)\) == 1 &&\s+option\[0\] == '0'\);")
        self.assertIn('ReplayAndSubmit(queue, count, lists)', execute)
        owner = (ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp').read_text()
        submit = body(owner, 'static HRESULT submit_owner(')
        self.assertLess(submit.index('->flush('), submit.index('AgxD3d12QueueWaitForOwner('))
        self.assertIn('owner->Runtime.RenderSyncObject, fence', submit)
        self.assertIn('if (!ordered)', submit)
        self.assertIn('retired = AgxWin32AsahiContextRetire(', submit)
        destroy = body(owner, 'extern "C" HRESULT AgxD3d12OwnerDestroy(')
        self.assertIn('if (owner->Context)', destroy)
        self.assertLess(destroy.index('AgxWin32AsahiContextRetire('), destroy.index('AgxWin32AsahiContextDestroy('))


if __name__ == '__main__':
    unittest.main()
