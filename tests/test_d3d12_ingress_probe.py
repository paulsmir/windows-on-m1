"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
C84 premise diagnostic (D3D12-C84 revision 1): the probe must signal one UMD fence on the queue
context and one on the second context with the same full-width value, never leak a half-created
fence pair, treat the device-removal sentinel as "not passed", and stay default-off and
behaviour-neutral in the DDI (sampled at queue creation, receipt-only, bounded poll).
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ingress_probe.h'
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'

SOURCE = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include <vector>
using UINT = unsigned; using UINT64 = uint64_t; using ULONGLONG = uint64_t;
using HANDLE = void *; using D3DKMT_HANDLE = unsigned; using HRESULT = int32_t;
constexpr HRESULT S_OK=0, E_FAIL=-1, E_INVALIDARG=-2;
#define SUCCEEDED(h) ((h)>=0)
#define FAILED(h) ((h)<0)
enum { D3DDDI_MONITORED_FENCE = 5 };
struct D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 {
 struct { int Type; struct { UINT64 InitialFenceValue; void *FenceValueCPUVirtualAddress; UINT EngineAffinity; } MonitoredFence; } Info;
 D3DKMT_HANDLE hSyncObject;
};
struct D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT { D3DKMT_HANDLE hSyncObject; };
struct D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU {
 HANDLE hContext; UINT ObjectCount; const D3DKMT_HANDLE *ObjectHandleArray; const UINT64 *MonitoredFenceValueArray;
};
struct D3DDDI_DEVICECALLBACKS {
 HRESULT (*pfnCreateSynchronizationObject2Cb)(HANDLE, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *);
 HRESULT (*pfnSignalSynchronizationObjectFromGpuCb)(HANDLE, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU *);
 HRESULT (*pfnDestroySynchronizationObjectCb)(HANDLE, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *);
};
static HANDLE device=(HANDLE)1, qctx=(HANDLE)3, second=(HANDLE)4;
static UINT64 cells[8]; static unsigned created, destroyed, fail_create_at=99, null_va_at=99;
static std::vector<D3DKMT_HANDLE> live;
static struct { HANDLE ctx; D3DKMT_HANDLE obj; UINT64 v; } sig[16]; static unsigned sigs; static HRESULT sig_result=S_OK;
static HRESULT create(HANDLE h, D3DDDICB_CREATESYNCHRONIZATIONOBJECT2 *c) {
 assert(h==device && c->Info.Type==D3DDDI_MONITORED_FENCE && c->Info.MonitoredFence.InitialFenceValue==0);
 if (created==fail_create_at) { ++created; return E_FAIL; }
 c->hSyncObject = 100 + created;
 c->Info.MonitoredFence.FenceValueCPUVirtualAddress = created==null_va_at ? nullptr : &cells[created];
 live.push_back(c->hSyncObject); ++created; return S_OK;
}
static HRESULT destroy(HANDLE h, const D3DDDICB_DESTROYSYNCHRONIZATIONOBJECT *d) {
 assert(h==device);
 for (auto it=live.begin(); it!=live.end(); ++it) if (*it==d->hSyncObject) { live.erase(it); ++destroyed; return S_OK; }
 assert(!"double or unknown destroy"); return E_FAIL;
}
static HRESULT signal(HANDLE h, const D3DDDICB_SIGNALSYNCHRONIZATIONOBJECTFROMGPU *s) {
 assert(h==device && s->ObjectCount==1);
 sig[sigs].ctx=s->hContext; sig[sigs].obj=*s->ObjectHandleArray; sig[sigs].v=*s->MonitoredFenceValueArray; ++sigs;
 return sig_result;
}
#include "agx_d3d12_ingress_probe.h"
static UINT64 clock_us; static UINT64 tick() { return clock_us += 100; }
int main() {
 D3DDDI_DEVICECALLBACKS k={create,signal,destroy}, missing={create,nullptr,destroy};
 AgxD3d12IngressProbe p={};
 assert(AgxD3d12IngressProbeCreateFences(&missing,device,&p)==E_INVALIDARG && created==0);
 // a failed second fence leaves nothing live
 fail_create_at=1; assert(FAILED(AgxD3d12IngressProbeCreateFences(&k,device,&p))); assert(live.empty() && !p.fence[0] && !p.fence[1]);
 fail_create_at=99; created=0;
 null_va_at=1; assert(FAILED(AgxD3d12IngressProbeCreateFences(&k,device,&p))); assert(live.empty());
 null_va_at=99; created=0; memset(cells,0,sizeof(cells));
 assert(AgxD3d12IngressProbeCreateFences(&k,device,&p)==S_OK && live.size()==2);
 // no second context: refuse without signalling
 HRESULT st=S_OK;
 assert(AgxD3d12IngressProbeSignal(&k,device,&p,qctx,&st)==0 && st==E_INVALIDARG && sigs==0);
 p.second=second;
 assert(AgxD3d12IngressProbeSignal(&k,device,&p,qctx,&st)==1 && st==S_OK && sigs==2);
 assert(sig[0].ctx==qctx && sig[0].obj==p.fence[0] && sig[0].v==1);
 assert(sig[1].ctx==second && sig[1].obj==p.fence[1] && sig[1].v==1);
 // full-width sequence, same value on both contexts
 p.sequence=0xfffffffffull;
 assert(AgxD3d12IngressProbeSignal(&k,device,&p,qctx,&st)==0x1000000000ull && sig[2].v==sig[3].v && sig[3].v==0x1000000000ull);
 // a refused signal does not advance the sequence
 sig_result=E_FAIL; const UINT64 before=p.sequence;
 assert(AgxD3d12IngressProbeSignal(&k,device,&p,qctx,&st)==0 && st==E_FAIL && p.sequence==before);
 sig_result=S_OK;
 // poll: fence 0 passed, fence 1 never (held context) -> timeout keeps 0xffffffff
 UINT passed[2];
 *p.value[0]=p.sequence; *p.value[1]=p.sequence-1;
 clock_us=0; AgxD3d12IngressProbePoll(&p,p.sequence,1000u,tick,passed);
 assert(passed[0]!=0xffffffffu && passed[0]<=200 && passed[1]==0xffffffffu);
 // removal sentinel is not "passed"
 *p.value[1]=~0ull; clock_us=0; AgxD3d12IngressProbePoll(&p,p.sequence,500u,tick,passed);
 assert(passed[1]==0xffffffffu);
 *p.value[1]=p.sequence; clock_us=0; AgxD3d12IngressProbePoll(&p,p.sequence,500u,tick,passed);
 assert(passed[0]!=0xffffffffu && passed[1]!=0xffffffffu);
 AgxD3d12IngressProbePoll(&p,0,500u,tick,passed); assert(passed[0]==0xffffffffu && passed[1]==0xffffffffu);
 assert(AgxD3d12IngressProbeDestroyFences(&k,device,&p)==S_OK && live.empty() && !p.value[0]);
 assert(AgxD3d12IngressProbeDestroyFences(&k,device,&p)==S_OK); // idempotent
}
'''


def body(source, start):
    i = source.index(start)
    j = source.index('{', i)
    depth = 0
    for k in range(j, len(source)):
        depth += {'{': 1, '}': -1}.get(source[k], 0)
        if depth == 0:
            return source[i:k + 1]
    raise AssertionError(start)


class IngressProbe(unittest.TestCase):
    def test_callback_protocol(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory)
            (path / 'test.cpp').write_text(SOURCE)
            subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I', str(HEADER.parent), str(path / 'test.cpp'), '-o', str(path / 'test')], check=True)
            subprocess.run([str(path / 'test')], check=True)

    def test_ddi_default_off_and_receipt_only(self):
        source = DDI.read_text()
        create = body(source, 'static void IngressProbeCreate(')
        self.assertIn('"APPLE_AGX_D3D12_INGRESS_PROBE"', create)
        # mode 1 (premise probe), 2 (C84 receipt, tests/test_d3d12_ingress_receipt.py) or 3 (C2 prototype,
        # tests/test_d3d12_c2_ddi.py); anything else = off
        self.assertRegex(create, r"!= 1 \|\|\s+\(option\[0\] != '1' && option\[0\] != '2' && option\[0\] != '3'\)\)\s+return;")
        execute = body(source, 'static void IngressProbeExecute(')
        self.assertTrue(execute.lstrip().split('{', 1)[1].lstrip().startswith('if (!queue->ingress_probe) return;'))
        # nothing waits on the probe fences: no GPU or CPU wait callback in the diagnostic
        for name in ('IngressProbeCreate', 'IngressProbeDestroy', 'IngressProbeExecute'):
            text = body(source, 'static void ' + name + '(')
            self.assertNotIn('WaitForSynchronizationObject', text, name)
        self.assertIn('5000u', execute)  # bounded poll
        ecl = body(source, 'static VOID APIENTRY ExecuteCommandLists(')
        self.assertLess(ecl.index('IngressProbeExecute(queue, swapchain)'), ecl.index('AgxD3d12OwnerLock(owner)'))
        destroy = body(source, 'static VOID APIENTRY DestroyCommandQueue(')
        self.assertLess(destroy.index('IngressProbeDestroy(device, queue)'), destroy.index('pfnDestroyContextCb(queue->runtime, &destroy)'))

    def test_windows_targets(self):
        sdk = ROOT / '.local/reference/winsdk26100'
        if not (sdk / 'msvc/vcruntime.h').exists():
            self.skipTest('pinned SDK/MSVC headers absent')
        source = '#include <windows.h>\ntypedef _Return_type_success_(return >= 0) LONG NTSTATUS;\n' \
                 '#include <d3d10umddi.h>\n#include "agx_d3d12_ingress_probe.h"\n' \
                 'UINT64 f(const D3DDDI_DEVICECALLBACKS *k, HANDLE d, HANDLE c, AgxD3d12IngressProbe *p) {\n' \
                 ' HRESULT s; UINT passed[2]; UINT64 v = AgxD3d12IngressProbeSignal(k, d, p, c, &s);\n' \
                 ' AgxD3d12IngressProbePoll(p, v, 5000u, []() { return UINT64{0}; }, passed);\n' \
                 ' if (FAILED(AgxD3d12IngressProbeCreateFences(k, d, p))) return 0;\n' \
                 ' return v + AgxD3d12IngressProbeDestroyFences(k, d, p); }\n'
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'check.cpp'
            path.write_text(source)
            for target in ('i686', 'x86_64', 'aarch64'):
                command = ['clang++', '-target', target + '-pc-windows-msvc', '-std=c++17', '-fms-extensions',
                           '-fms-compatibility', '-fsyntax-only', '-Wno-ignored-attributes',
                           '-Wno-ignored-pragma-intrinsic', '-Wno-nonportable-include-path', '-Wno-pragma-pack',
                           '-I', str(HEADER.parent)]
                for sub in ('um', 'shared', 'ucrt', 'msvc'):
                    command += ['-I', str(sdk / sub)]
                result = subprocess.run(command + [str(path)], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, target + result.stdout + result.stderr)


class DiagnosticBuildOnly(unittest.TestCase):
    """Architect 2026-11-27: the diagnostic is compiled in only under APPLE_AGX_D3D12_DIAG_INGRESS, which only the
    experiment recipe sets (vcxproj AppleAgxDiagIngress / env AppleAgxDiagIngress=true for the x64/x86 scripts), and
    tools/agx_diag_absent.py refuses a standing candidate that carries its markers."""
    def test_every_diagnostic_site_is_under_the_define(self):
        src = DDI.read_text()
        for site in ('#include "agx_d3d12_ingress_probe.h"', 'AgxD3d12IngressProbe ingress;',
                     'IngressProbeCreate(device, queue, arg->hRTCommandQueue', 'IngressProbeDestroy(device, queue);',
                     'IngressProbeExecute(queue, swapchain);', 'static void IngressProbeCreate('):
            i = src.index(site)
            guard = src.rfind('#if', 0, i)
            self.assertGreater(src.rfind('#endif', 0, i), -2)
            self.assertLess(src.rfind('#endif', 0, i), guard, site)
            self.assertIn('APPLE_AGX_D3D12_DIAG_INGRESS', src[guard:src.index('\n', guard)], site)

    def test_build_paths_set_the_define_only_on_request(self):
        umd = ROOT / 'drivers/apple-agx/render-admission/umd'
        proj = (umd / 'AppleAgxRenderAdmissionUmd.vcxproj').read_text()
        self.assertIn("<AppleAgxDiagIngressDefinition Condition=\"'$(AppleAgxDiagIngress)' == 'true'\">"
                      "APPLE_AGX_D3D12_DIAG_INGRESS=1;</AppleAgxDiagIngressDefinition>", proj)
        self.assertIn('$(AppleAgxDiagIngressDefinition)%(PreprocessorDefinitions)', proj)
        self.assertEqual(proj.count('APPLE_AGX_D3D12_DIAG_INGRESS'), 1)
        for f in ('build-umd-x64.ps1', 'build-umd-x86-native.ps1'):
            text = (umd / f).read_text()
            self.assertIn("if ($env:AppleAgxDiagIngress -eq 'true') { $defines += '/DAPPLE_AGX_D3D12_DIAG_INGRESS=1' }", text)
            self.assertEqual(text.count('APPLE_AGX_D3D12_DIAG_INGRESS'), 1, f)

    def test_package_check(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location('g', ROOT / 'tools/agx_diag_absent.py')
        g = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(g)
        with tempfile.TemporaryDirectory() as d:
            p = Path(d)
            (p / 'AppleAgxRenderAdmissionUmd.dll').write_bytes(b'MZ' + b'\0' * 64 + b'measure-d3d12-queue-sync\0')
            self.assertEqual(g.main([d]), 0)                              # standing: absent
            self.assertEqual(g.main([d, '--expect', 'c84-ingress']), 1)   # experiment built without the define
            markers = b'\0'.join(g.FEATURES['c84-ingress'])
            (p / 'AppleAgxRenderAdmissionUmdX64.dll').write_bytes(b'MZ' + markers)
            self.assertEqual(g.main([d]), 1)                              # standing candidate carrying it: refused
            self.assertEqual(g.main([d, '--expect', 'c84-ingress']), 0)
            (p / 'AppleAgxRenderAdmissionUmdX64.dll').write_bytes(b'MZ' + g.FEATURES['c84-ingress'][1])
            self.assertEqual(g.main([d, '--expect', 'c84-ingress']), 1)   # partial
            self.assertEqual(g.main([d]), 1)
        # the receipt tags the DDI emits are exactly the markers the check looks for
        src = DDI.read_text()
        for m in g.FEATURES['c84-ingress']:
            self.assertIn('"' + m.decode() + '"', src)


if __name__ == '__main__':
    unittest.main()
