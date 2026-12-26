"""APPLE_AGX_D3D12_ASYNC_PSO: pipelines compiled beside the game.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A draw replayed with an unfinished program, a replay that waits under the owner's lock for a compile that needs it, a
pipeline compiled twice or used after its destruction, a failed compile nobody is told of, a compile inside a replay that
gives up the replay's lock; and a switch that changes anything while it is off.
"""
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest
from tests.test_d3d12_root_signature_identity import block

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'
LIFECYCLE = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py'

LOCK = r"""
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
using LONG = int; using ULONG_PTR = uintptr_t; using HANDLE = void *; using DWORD = unsigned;
static std::atomic<DWORD> ids{1};
static DWORD GetCurrentThreadId() { static thread_local DWORD id = ids++; return id; }
struct CRITICAL_SECTION { std::recursive_mutex m; HANDLE OwningThread = nullptr; LONG RecursionCount = 0; };
static void EnterCriticalSection(CRITICAL_SECTION *c) { c->m.lock(); c->OwningThread = (HANDLE)(ULONG_PTR)GetCurrentThreadId(); ++c->RecursionCount; }
static void LeaveCriticalSection(CRITICAL_SECTION *c) { if (!--c->RecursionCount) c->OwningThread = nullptr; c->m.unlock(); }
struct AGX_D3D12_OWNER { CRITICAL_SECTION Lock; };
@@OWNER@@
static bool free_now(AGX_D3D12_OWNER &o) { // for another thread
  bool got = false;
  std::thread([&] { got = o.Lock.m.try_lock(); if (got) o.Lock.m.unlock(); }).join();
  return got;
}
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
  AGX_D3D12_OWNER o;
  AgxD3d12OwnerCompileOutside(&o);
  owner_compile_outside(1); owner_compile_outside(0); // the map step: no lock held, none taken
  CHECK(free_now(o) && !o.Lock.RecursionCount);
  for (int depth = 1; depth <= 2; ++depth) { // graphics take the lock once, compute twice
    for (int i = 0; i < depth; ++i) EnterCriticalSection(&o.Lock);
    for (int part = 0; part < 2; ++part) {
      CHECK(!free_now(o));
      owner_compile_outside(1);
      CHECK(free_now(o));
      owner_compile_outside(0);
      CHECK(!free_now(o) && o.Lock.RecursionCount == depth);
    }
    for (int i = 0; i < depth; ++i) LeaveCriticalSection(&o.Lock);
    CHECK(free_now(o));
  }
  AgxD3d12OwnerCompileOutside(nullptr);
  EnterCriticalSection(&o.Lock); // the switch off, or a compile by the replay itself
  owner_compile_outside(1);
  CHECK(!free_now(o));
  owner_compile_outside(0);
  AgxD3d12OwnerCompileOutside(&o); // asked for inside a replay: the replay keeps its lock
  EnterCriticalSection(&o.Lock);
  owner_compile_outside(1);
  CHECK(!free_now(o));
  owner_compile_outside(0);
  CHECK(o.Lock.RecursionCount == 2);
  std::puts("COMPILE_OUTSIDE_PASS");
}
"""


class AsyncPso(unittest.TestCase):
    def run_cpp(self, source, wanted, sanitizers=('thread', 'address,undefined')):
        with tempfile.TemporaryDirectory(prefix='agx-async-pso-') as directory:
            path = Path(directory) / 'test.cpp'
            path.write_text(source)
            for sanitizer in sanitizers:
                exe = Path(directory) / 'async-pso'
                build = subprocess.run(
                    [os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-g', '-pthread', '-Wall', '-Wextra', '-Werror',
                     '-Wno-nontrivial-memcall', '-Wno-unknown-warning-option', f'-fsanitize={sanitizer}', '-I', str(DDI.parent),
                     '-I', str(ROOT / 'tests'), str(path), '-o', str(exe)], capture_output=True, text=True, timeout=120)
                self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                env = dict(os.environ, TSAN_OPTIONS='halt_on_error=1:exitcode=66')
                run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=100)
                self.assertEqual(run.returncode, 0, sanitizer + run.stdout + run.stderr)
                self.assertIn(wanted, run.stdout)

    def test_worker_lifetimes(self):
        self.run_cpp((ROOT / 'tests/d3d12_async_pso_fixture.cpp').read_text(), 'ASYNC_PSO_PASS')

    def test_creation_recording_and_execution(self):
        ddi = DDI.read_text()
        functions = [block(ddi, 'static HRESULT EagerCompileNow('), block(ddi, 'static UINT64 PsoClock('),
                     block(ddi, 'static UINT PsoMicroseconds('), block(ddi, 'static HRESULT MapPipeline('),
                     block(ddi, 'static HRESULT FinishPipeline('),
                     block(ddi, 'static void AsyncPsoCompile('), block(ddi, 'static void AsyncPsoRun('),
                     block(ddi, 'static bool AsyncPsoSubmit('),
                     block(ddi, 'static void EagerCompilePipeline(AgxD3d12Device *device, AgxD3d12PipelineState *pso, '
                                'const AgxD3d12RootSignature *root) {'),
                     block(ddi, 'static HRESULT CompileForRecord('), block(ddi, 'static const AGX_D3D12_COMPUTE &RecordCompute('),
                     block(ddi, 'static const AGX_D3D12_GRAPHICS &RecordGraphics('), block(ddi, 'static HRESULT PipelinesReady(')]
        fixture = (ROOT / 'tests/d3d12_async_pso_ddi_fixture.cpp').read_text()
        for mark, text in (('/* MAPS */', block(ddi, 'struct AgxD3d12PipelineMaps {') + ';'), ('/* DDI */', '\n'.join(functions)),
                           ('/* DESTROY */', block(ddi, 'if (device && pso && pso->maps) {'))):
            self.assertEqual(fixture.count(mark), 2 if mark == '/* DDI */' else 1)
            head, tail = fixture.rsplit(mark, 1)
            fixture = head + text + tail
        self.run_cpp(fixture, 'ASYNC_PSO_DDI_PASS')

    def test_a_compile_leaves_only_its_own_lock(self):
        owner = OWNER.read_text().replace('extern "C" ', '')
        start = owner.index('static thread_local AGX_D3D12_OWNER *t_compile_outside;')
        end = owner.index('void (*AgxWin32CompileOutsideHook)(int leave);', start)
        self.run_cpp(LOCK.replace('@@OWNER@@', owner[start:end]), 'COMPILE_OUTSIDE_PASS', ('address,undefined',))

    def test_both_executions_wait_before_the_owner_lock(self):
        source = DDI.read_text()
        for name in ('static VOID APIENTRY ExecuteCommandLists(', 'static HRESULT IngressReplay('):
            body = block(source, name)
            self.assertLess(body.index('PipelinesReady('), body.index('AgxD3d12OwnerLock(owner)'))

    def test_recording_reads_no_unfinished_pipeline(self):
        source = DDI.read_text()
        for name in ('static UINT ResolveRoot(', 'static void RecordDispatch(', 'static void RecordDraw(', 'static bool DegenerateDraw('):
            # with maps the second half is not read
            text = block(source, name).replace('(pso->maps || pso->graphics.Vs)', '')
            self.assertIsNone(re.search(r'pso->(compute|graphics)\b(?!_)', text), name)

    def test_brackets_hold_only_the_shader_itself(self):
        """The projected agx_state.c leaves the lock around the passes and the compiler, not around a buffer."""
        spec = importlib.util.spec_from_file_location('lifecycle', LIFECYCLE)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        call = ('   agx_shader_initialize(dev, so, nir, ctx->support_lod_bias, ctx->robust,\n'
                '                         ctx->windows_d3d_robust);\n')
        state = ('int x;\n\nstatic struct agx_compiled_shader *\nagx_compile_nir(int a)\n{\n   calloc();\n'
                 '   if (agx_win32_soft_faults(dev))\n      NIR_PASS();\n\n   agx_compile_shader_nir(nir, &key, &compiled->b);\n'
                 '   agx_bo_create();\n}\n\nstatic void *\nagx_create_shader_state(int a)\n{\n' + call + '   agx_get_shader_variant();\n}\n'
                 '\nstatic void *\nagx_create_compute_state(int a)\n{\n' + call + '   agx_get_shader_variant();\n}\n')
        with tempfile.TemporaryDirectory(prefix='agx-outside-') as directory:
            path = Path(directory) / 'src/gallium/drivers/asahi/agx_state.c'
            path.parent.mkdir(parents=True)
            path.write_text(state)
            module.project_compile_outside(Path(directory), lambda name, text: (Path(directory) / name).write_text(text))
            out = path.read_text()
        parts = re.findall(r'   agx_win32_compile_outside\(1\);\n(.*?)   agx_win32_compile_outside\(0\);\n', out, re.S)
        self.assertEqual(len(parts), 3)
        self.assertEqual(sum('agx_shader_initialize(' in p for p in parts), 2)
        self.assertEqual(sum('agx_compile_shader_nir(' in p for p in parts), 1)
        for part in parts:
            self.assertNotRegex(part, r'agx_bo_|return|variant|calloc')
        self.assertLess(out.index('agx_win32_compile_outside(int leave)'), out.index('agx_compile_nir('))

    def test_slot_maps_come_from_the_compile_s_own_translation(self):
        owner = OWNER.read_text()
        for name in ('static void *create_shader(', 'extern "C" HRESULT AgxD3d12OwnerMapGraphics('):
            self.assertIn('translate_stage(', block(owner, name))
        for name in ('HRESULT AgxD3d12OwnerCreateComputeFlags(AGX_D3D12_OWNER *owner, const UINT *tokens, unsigned flags,\n',
                     'extern "C" HRESULT AgxD3d12OwnerMapCompute('):
            self.assertIn('translate_compute(', block(owner, name))

    def test_teardown_order(self):
        source = DDI.read_text()
        device = block(source, 'static void APIENTRY DestroyDevice(')
        # A running compile uses the published identity (the allocation bridge looks the device up) and the owner.
        self.assertLess(device.index('async_pso.Shutdown()'), device.index('RetireDeviceIdentity(device)'))
        self.assertLess(device.index('async_pso.Shutdown()'), device.index('AgxD3d12OwnerDestroy('))
        pipeline = block(source, 'D3D12DDI_HPIPELINESTATE pso_handle) {')
        self.assertLess(pipeline.index('async_pso.Forget(pso)'), pipeline.index('AgxD3d12OwnerDestroyCompute('))

    def test_off_unless_one(self):
        source = DDI.read_text()
        gate = block(source, 'static bool AsyncPsoEnabled() {')
        self.assertIn('"APPLE_AGX_D3D12_ASYNC_PSO"', gate)
        self.assertIn("flag[0] == '1' ? 1 : 2", gate)
        self.assertIn('if (!AsyncPsoEnabled()', block(source, 'static bool AsyncPsoSubmit('))
        self.assertIn('AsyncPsoEnabled() ? owner : nullptr', block(source, 'struct AgxD3d12CompileScope {'))


if __name__ == '__main__':
    unittest.main()
