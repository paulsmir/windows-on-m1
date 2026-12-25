"""Layered rendering through the real job builder, storage rule and the copy
the firmware reads.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Listed in tests/g4_layers_test.c. Here: one layer stays word for word what the
driver built before layered rendering (GOLDEN, digests of commit 6c7428f15's
own code over the scene sizes, the arena and every firmware-visible object),
and a layered render that does not fit resets its batch without a fault.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / 'drivers/apple-agx/shared'
MESA = ROOT / 'drivers/apple-agx/mesa'
SOURCES = ('g4_builder', 'g4_submit', 'render_template.generated', 'render_template_rebase',
           'render_template_vm_slot', 'relocation', 'exp208_adapter', 'render_shared_memory',
           'g13_compute_work', 'exp208_gdi', 'exp208_framebuffer', 'gdi', 'memory',
           'exp208_dynamic')
GOLDEN = '''
1c94849c73a95ce5
5aaf37d960879afd
22d0227bb52173ed
53a5bbd5179d5a46
ed9640f4608f71a5
d89645ee4970cc6f
23a29a2ba5e67364
67806aed8fe6a228
e4be0ed8c857df93
'''.split()


class Layers(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='g4-layers-')
        cls.exe = Path(cls.tmp.name) / 'layers'
        subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-g', '-Wall', '-Wextra',
                        '-Werror', '-DLAYERS', '-fsanitize=address,undefined',
                        '-I', str(SHARED / 'include'), '-I', str(MESA / 'winsys'),
                        '-I', str(ROOT / 'tests'), str(ROOT / 'tests/g4_layers_test.c'),
                        *(str(SHARED / f'src/apple_agx_{n}.c') for n in SOURCES),
                        '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_one_layer_is_byte_identical(self):
        out = subprocess.run([str(self.exe), 'golden'], check=True, capture_output=True, text=True)
        self.assertEqual(out.stdout.split(), GOLDEN)

    def test_layers(self):
        run = subprocess.run([str(self.exe)], capture_output=True, text=True, timeout=120)
        self.assertEqual((run.returncode, run.stdout), (0, 'PASS\n'), run.stdout + run.stderr)

    def test_a_dropped_batch_is_no_fault(self):
        submit = (MESA / 'scripts/native-asahi-batch-lifecycle.py').read_text()
        submit = submit[submit.index("s=body(s,'agx_batch_submit'"):]
        submit = submit[:submit.index("s=body(s,'agx_sync_batch'")]
        dropped = submit.index('AgxWin32AsahiBatchDropped(batch)')
        self.assertLess(dropped, submit.index('any_faults'))
        self.assertLess(submit.index('agx_batch_reset(ctx, batch);', dropped), submit.index('any_faults'))


if __name__ == '__main__':
    unittest.main()
