"""APPLE_AGX_D3D12_ASYNC_PSO: a pipeline compiled by the worker keeps its
storage until the worker is done, is compiled once, from the root signature
it was created with, and the switch is off unless its value is exactly 1."""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from tests.test_d3d12_root_signature_identity import block

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'


class AsyncPso(unittest.TestCase):
    def test_worker_lifetimes(self):
        with tempfile.TemporaryDirectory(prefix='agx-async-pso-') as directory:
            for sanitizer in ('thread', 'address,undefined'):
                exe = Path(directory) / 'async-pso'
                build = subprocess.run(
                    [os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-g', '-pthread', '-Wall', '-Wextra',
                     '-Werror', f'-fsanitize={sanitizer}', '-I', str(DDI.parent),
                     str(ROOT / 'tests/d3d12_async_pso_fixture.cpp'), '-o', str(exe)],
                    capture_output=True, text=True, timeout=120)
                self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
                env = dict(os.environ, TSAN_OPTIONS='halt_on_error=1:exitcode=66:symbolize=0')
                run = subprocess.run([str(exe)], env=env, capture_output=True, text=True, timeout=120)
                self.assertEqual(run.returncode, 0, sanitizer + run.stdout + run.stderr)
                self.assertIn('ASYNC_PSO_PASS', run.stdout)

    def test_teardown_order(self):
        source = DDI.read_text()
        device = block(source, 'static void APIENTRY DestroyDevice(')
        # A running compile uses the published identity (the allocation
        # bridge looks the device up) and the owner.
        self.assertLess(device.index('async_pso.Shutdown()'), device.index('RetireDeviceIdentity(device)'))
        self.assertLess(device.index('async_pso.Shutdown()'), device.index('AgxD3d12OwnerDestroy('))
        pipeline = block(source, 'D3D12DDI_HPIPELINESTATE pso_handle) {')
        self.assertLess(pipeline.index('async_pso.Forget(pso)'), pipeline.index('AgxD3d12OwnerDestroyCompute('))

    def test_worker_never_reads_the_root_signature(self):
        source = DDI.read_text()
        self.assertIn('EagerCompileNow(device, pso, nullptr, &views)', block(source, 'static void AsyncPsoRun('))
        for name in ('static HRESULT CompileCompute(', 'static HRESULT CompileGraphics('):
            body = block(source, name)
            self.assertIn('if (views) pso->root_views = *views;\n    else RootViews(root, &pso->root_views);', body)
            self.assertEqual(body.count('RootViews(root'), 1)

    def test_off_unless_one(self):
        source = DDI.read_text()
        gate = block(source, 'static bool AsyncPsoEnabled() {')
        self.assertIn('"APPLE_AGX_D3D12_ASYNC_PSO"', gate)
        self.assertIn("flag[0] == '1' ? 1 : 2", gate)
        self.assertIn('if (!AsyncPsoEnabled()', block(source, 'static bool AsyncPsoSubmit('))


if __name__ == '__main__':
    unittest.main()
