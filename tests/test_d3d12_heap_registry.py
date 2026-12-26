"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The registry of heaps by GPU address dropped every heap after the 4096th
without an error, so its root, vertex and index buffer addresses resolved to
nothing. The registry must hold any number of heaps, resolve an address to
the oldest registered heap that contains it, survive removal in the middle,
and fail the create call when it cannot grow. The production functions run
against a plain list; each planted error must be detected.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from tests.test_d3d12_root_signature_identity import block

ROOT = Path(__file__).resolve().parents[1]
FUNCTIONS = ('static UINT64 DescriptorHeapBytes(', 'static AGX_D3D12_BUFFER HeapBuffer(',
             'static UINT HeapEntriesUpTo(', 'static void HeapUpdateReach(', 'static HRESULT RegisterHeap(',
             'static void UnregisterHeap(', 'static AgxD3d12Heap *HeapAt(')
PLANTED = {
    'silent drop at the first capacity': ('            hr = E_OUTOFMEMORY;\n        }\n    }\n    if (SUCCEEDED(hr)) {\n        const UINT i',
                                          '        }\n    }\n    if (device->heap_count < device->heap_capacity) {\n        const UINT i'),
    'limit of 4096': ('if (SUCCEEDED(hr)) {\n        const UINT i', 'if (SUCCEEDED(hr) && device->heap_count < 4096u) {\n        const UINT i'),
    'removal swaps the last entry in': ('memmove(device->heaps + i - 1, device->heaps + i, (device->heap_count - (i - 1)) * sizeof(AgxD3d12HeapEntry));',
                                        'device->heaps[i - 1] = device->heaps[device->heap_count];'),
    'overlap ignored': ('const UINT64 reach = at && entry[-1].reach > end ? entry[-1].reach : end;', 'const UINT64 reach = end;'),
    'newest overlapping heap wins': ('entry->order < order && ', ''),
    'create ignores the registry': ('native = RegisterHeap(device, heap);', '(void)RegisterHeap(device, heap);'),
}


class HeapRegistry(unittest.TestCase):
    def run_source(self, source):
        # CreateHeap: the owner path only (the kernel fallback registers nothing)
        create = block(source, 'static HRESULT CreateHeap(')
        create = create[:create.index('#endif')] + '#endif\n    return E_FAIL;\n}'
        create = create.replace('    const D3DDDI_DEVICECALLBACKS *k = device->kernel;\n', '')
        # ReleaseHeap: likewise
        release = block(source, 'static void ReleaseHeap(')
        release = release[:release.index('#endif')] + '#endif\n}'
        types = block(source, 'struct AgxD3d12Heap {') + ';\n' + block(source, 'struct AgxD3d12HeapEntry {') + ';\n'
        actual = '\n'.join([block(source, m) for m in FUNCTIONS] + [release, create] +
                           ['static SRWLOCK g_heap_backing_lock = SRWLOCK_INIT;'] +
                           [block(source, m) for m in ('static HRESULT EnsureHeapBacking(', 'static HRESULT CreateReservedBuffer(',
                                                       'static HRESULT CreateReservedTexture(')])
        fixture = (ROOT / 'tests/d3d12_heap_registry_fixture.cpp').read_text()
        with tempfile.TemporaryDirectory(prefix='agx-heap-registry-') as directory:
            cpp, exe = Path(directory) / 'registry.cpp', Path(directory) / 'registry'
            cpp.write_text(fixture.replace('/* CURRENT_TYPES */', types).replace('/* CURRENT_FUNCTIONS */', actual))
            build = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-g',
                                    '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
                                    '-DAPPLE_AGX_D3D12_NATIVE_OWNER=1', '-I', str(ROOT / 'drivers/apple-agx/d3d12'),
                                    str(cpp), '-o', str(exe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    def setUp(self):
        self.source = (ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp').read_text()

    def test_registry_and_create_failure(self):
        run = self.run_source(self.source)
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        self.assertIn('HEAP_REGISTRY_PASS', run.stdout)

    def test_planted_errors_are_detected(self):
        for name, (good, bad) in PLANTED.items():
            with self.subTest(name):
                self.assertEqual(self.source.count(good), 1)
                run = self.run_source(self.source.replace(good, bad))
                self.assertNotEqual(run.returncode, 0, name)
                self.assertIn('HEAP_REGISTRY_FAIL', run.stderr)

    def test_device_owns_the_array(self):
        destroy = block(self.source, 'static void APIENTRY DestroyDevice(')
        self.assertLess(destroy.index('AgxD3d12OwnerDestroy('), destroy.index('free(device->heaps);'))


if __name__ == '__main__':
    unittest.main()
