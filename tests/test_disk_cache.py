"""EXP3286: finished shaders across process runs, in the D3D12 runtime's cache.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A damaged, cut or foreign
entry that is used, a key or value that holds an address of the process (no hit
in the next run), a second run that still translates or compiles or that gets
another shader, an entry whose checksum is right but that holds a count, an
index or an offset beyond its limit, a feature offered without the switch or in
a process with more rights than its user's programs, and NIR from the
disk in a process that chose the other kinds only, and a call into the
runtime while a driver lock may be held or without the pipeline's handle.
"""
from pathlib import Path
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tests')]
import test_pass_store  # noqa: E402
from test_dxbc_to_nir import local_tree, host_flags  # noqa: E402

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
OWNER = WINSYS / 'agx_d3d12_windows.cpp'


def block(text, start):
    """The function or struct that begins with start, to its closing brace."""
    i = text.index(start)
    depth, j = 0, text.index('{', i)
    while True:
        depth += {'{': 1, '}': -1}.get(text[j], 0)
        j += 1
        if not depth:
            return text[i:j]


def blake3(mesa, build):
    return [str(build / 'src/util/blake3/libblake3.a'), str(build / 'src/util/libmesa_util.a')]


class DiskCache(unittest.TestCase):
    def compile(self, tmp, sources, *flags):
        mesa, build = local_tree('reference', 'mesa'), local_tree('accelerated-desktop-ad03', 'mesa-build')
        if not mesa or not build:
            self.skipTest('host Mesa build not available')
        includes = [*host_flags(build), '-I', str(mesa / 'src'), '-I', str(mesa / 'include'), '-I', str(WINSYS)]
        obj = tmp / 'disk.o'
        r = subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-g', *flags, *includes, '-c',
                            str(WINSYS / 'agx_win32_disk_cache.c'), '-o', str(obj)], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        self.assertNotIn('agx_win32_disk_cache.c', r.stderr)  # no warning in it
        exe = tmp / 'test'
        r = subprocess.run(['clang++' if sources.suffix == '.cpp' else 'clang', '-g', *flags,
                            *(['-std=c++17'] if sources.suffix == '.cpp' else ['-std=c11', *includes]), '-I', str(WINSYS),
                            str(sources), str(obj), *blake3(mesa, build), '-lpthread', '-o', str(exe)],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-3000:])
        return exe

    def test_damage_foreign_entries_and_threads(self):
        for sanitizer in ('address,undefined', 'thread'):
            with self.subTest(sanitizer), tempfile.TemporaryDirectory(prefix='disk-cache-') as tmp:
                exe = self.compile(Path(tmp), ROOT / 'tests/disk_cache_fixture.c', f'-fsanitize={sanitizer}')
                r = subprocess.run([str(exe)], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout), (0, 'DISK_CACHE_PASS\n'), r.stderr[-3000:])

    def test_feature_and_scope(self):
        header = local_tree('reference', 'wdk26100', 'd3d12umddi.h')
        if not header:
            self.skipTest('d3d12umddi.h not available')
        wdk, ddi = header.read_text(errors='replace'), DDI.read_text()

        def cut(start, end):
            i = wdk.index(start)
            return wdk[i:wdk.index(end, i) + len(end)]
        types = [cut('typedef enum D3D12DDI_FEATURE_0020', '} D3D12DDI_FEATURE_0020;'),
                 cut('typedef enum D3D12DDI_TABLE_TYPE', '} D3D12DDI_TABLE_TYPE;'),
                 cut('#define D3D12DDI_FEATURE_VERSION_SHADERCACHE_0021_0', '\n'),
                 cut('typedef struct D3D12DDI_SHADERCACHE_HASH', '} D3D12DDI_SHADERCACHE_CALLBACKS_0021;')]
        types = re.sub(r'\b_(?:In|Out|Inout)\w*_(?:\s*\([^)]*\))?', '', '\n'.join(types)).replace('CONST', 'const')
        gate = [block(ddi, f'static {name}(') for name in ('bool DiskSidIs', 'UINT DiskTokenRefusal', 'UINT DiskProcessRefusal')]
        functions = ['\n'.join([*gate, block(ddi, 'static uint32_t DiskCacheKinds()'), block(ddi, 'static bool DiskCacheEnabled()')]),
                     'static volatile LONG disk_get_error, disk_store_error, disk_calls;\n', 'static volatile LONG disk_us[AGX_WIN32_DISK_KINDS][3];',
                     block(ddi, 'struct AgxD3d12DiskScope {') + ';', block(ddi, 'static void DiskFeatureReceipt('),
                     block(ddi, 'static HRESULT APIENTRY GetSupportedExtendedFeatures0020('),
                     block(ddi, 'static HRESULT APIENTRY GetSupportedExtendedFeatureVersions0020('),
                     block(ddi, 'static HRESULT APIENTRY EnableExtendedFeature0020('),
                     block(ddi, 'static HRESULT APIENTRY SetExtendedFeatureCallbacks0021(')]
        self.assertTrue(functions[1] in ddi and functions[2] in ddi)
        source = (ROOT / 'tests/d3d12_disk_cache_ddi_fixture.cpp').read_text()
        source = source.replace('/* WDK */', types, 1)
        head, tail = source.rsplit('/* DDI */', 1)
        with tempfile.TemporaryDirectory(prefix='disk-ddi-') as tmp:
            path = Path(tmp) / 'ddi.cpp'
            path.write_text(head + '\n'.join(functions) + tail)
            exe = self.compile(Path(tmp), path, '-fsanitize=address,undefined')
            for setting in ([], ['0'], ['1'], ['2'], ['11']):
                r = subprocess.run([str(exe), *setting], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout), (0, 'DISK_DDI_PASS\n'), str(setting) + r.stderr[-2000:])
            # the kinds: each choice reaches the runtime and the receipt; no valid choice refuses the cache
            for kinds in ('1', '2', '3', '4', '5', '6', '7'):
                r = subprocess.run([str(exe), '1', '', '0', kinds], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout), (0, 'DISK_DDI_PASS\n'), kinds + r.stderr[-2000:])
            for kinds in ('0', '8', '9', 'x', '-', '06', '16', 'all'):
                r = subprocess.run([str(exe), '1', '', '7', kinds], capture_output=True, text=True)
                self.assertEqual((r.returncode, r.stdout), (0, 'DISK_DDI_PASS\n'), kinds + r.stderr[-2000:])
            r = subprocess.run([str(exe), '0', '', '0', 'x'], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            # one thing about the process each: the reason in the receipt, and no feature
            for process, reason in {'elevated': 2, 'high': 3, 'medium-plus': 3, 'system-level': 3, 'session0': 4, 'service': 5,
                                    'service-sid': 5, 'system': 6, 'local-service': 6, 'service-account': 6, 'dwm': 6,
                                    'font-host': 6, 'no-session': 1, 'no-token': 1, 'no-elevation': 1, 'no-level': 1,
                                    'no-user': 1, 'no-groups': 1, 'no-memory': 1,
                                    'low': 0, 'app-container': 0, 'entra': 0}.items():
                with self.subTest(process):
                    r = subprocess.run([str(exe), '1', process, str(reason)], capture_output=True, text=True)
                    self.assertEqual((r.returncode, r.stdout), (0, 'DISK_DDI_PASS\n'), r.stderr[-2000:])

    def test_the_runtime_is_entered_without_driver_locks(self):
        """Stores happen where the scope ends: it begins before the locks of the compile and of the slot maps."""
        ddi = DDI.read_text()
        self.assertEqual(len(re.findall(r'AgxD3d12DiskScope disk\(', ddi)), 2)
        self.assertLess(block(ddi, 'static HRESULT EagerCompileNow(').index('AgxD3d12DiskScope disk('),
                        block(ddi, 'static HRESULT EagerCompileNow(').index('CompileCompute('))
        maps = block(ddi, 'static HRESULT MapPipeline(')
        self.assertLess(maps.index('AgxD3d12DiskScope disk('), maps.index('AcquireSRWLockExclusive('))
        self.assertLess(maps.index('ReleaseSRWLockExclusive('), maps.index('return result;'))

    def test_identity(self):
        """The build, the GPU and every switch but the traces are in it; without the build there is no cache."""
        owner = OWNER.read_text()
        body = block(owner, 'extern "C" BOOL AgxD3d12OwnerDiskIdentity(')
        self.assertIn('usable = disk_switches(&identity) && usable;', body)
        for word in ('GpuGeneration', 'GpuVariant', 'PageBytes', 'Features'):
            self.assertIn('gpu.' + word, body)
        build = block(owner, 'static BOOL disk_build_identity(')
        self.assertTrue(build.rstrip('}').rstrip().endswith('return FALSE;'))
        traces = set(re.findall(r'"(\w+)="', block(owner, 'static BOOL disk_switches(')))
        self.assertEqual({t for t in traces if not re.search(r'TRACE|REFUSALS_ONLY|_CACHE(_CHECK)?$|ASYNC_PSO|DISK_CACHE_KINDS$', t)}, set())
        self.assertIn('APPLE_AGX_D3D12_DISK_CACHE_KINDS', traces)  # another choice reads the same entries
        # a switch that the translators, the passes or the compiler read never counts as a trace
        read = set()
        for source in [*(ROOT / 'drivers/apple-agx/mesa/dxbc').glob('*.c'), *(ROOT / 'drivers/apple-agx/mesa/dxil').glob('*.c*'),
                       *(ROOT / 'drivers/apple-agx/mesa/scripts').glob('*.py'), *WINSYS.glob('*.h')]:
            read |= set(re.findall(r'getenv\("(\w+)"\)', source.read_text()))
        self.assertGreater(len(read), 20)
        self.assertEqual(read & traces - {'APPLE_AGX_D3D12_PASS_CACHE', 'APPLE_AGX_D3D12_PASS_CACHE_CHECK'}, set())
        prefixes = re.findall(r'"(\w+_)"', block(owner, 'static BOOL disk_switches('))
        self.assertEqual({n for n in read if not n.startswith(tuple(prefixes))}, set())

    def test_no_key_is_built_without_a_scope(self):
        """Switched off, refused, or in another library: the memory store then does no work for the disk."""
        source = (ROOT / 'drivers/apple-agx/mesa/dxbc/dxbc_translation_cache.c').read_text()
        for name in ('from_disk(', 'dxbc_translation_cache_put('):
            body = block(source, '\n' + name)
            self.assertEqual(body.count('write_key(&other, in, false)'), 1)
            self.assertLess(body.index('agx_win32_disk_active(AGX_WIN32_DISK_TRANSLATION)'), body.index('write_key(&other, in, false)'))

    def test_forged_entries(self):
        """The checksum is right, one field is beyond its limit: a miss, the same shader, nothing kept in memory."""
        with tempfile.TemporaryDirectory(prefix='disk-forge-') as temp:
            fixture = test_pass_store.build(Path(temp))
            if fixture is None:
                self.skipTest('host Mesa, dxil-spirv or projection inputs not available')
            programs = [str(ROOT / 'tests/fixtures/dxil/conv-probe' / n) for n in ('ps_tex.dxil', 'vs.dxil', 'cs_srv.dxil')]
            r = subprocess.run([str(fixture), '--forge', *programs], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout[-800:] + r.stderr[-800:])
            refused = int(re.search(r'FORGE OK refused (\d+) accepted \d+', r.stdout).group(1))
            self.assertGreater(refused, 250)
            # a count beyond the value: refused before a byte behind the value is read (it may look valid or not)
            guard = Path('/usr/lib/libgmalloc.dylib')
            if guard.exists():
                r = subprocess.run([str(fixture), '--forge', programs[1]], capture_output=True, text=True,
                                   env={**os.environ, 'DYLD_INSERT_LIBRARIES': str(guard)})
                self.assertEqual(r.returncode, 0, r.stdout[-800:] + r.stderr[-800:])
                self.assertIn('GuardMalloc', r.stderr)
            r = subprocess.run([str(fixture), '--wide', programs[0]], capture_output=True, text=True)
            self.assertEqual((r.returncode, r.stdout), (0, 'WIDE OK\n'), r.stderr[-800:])

    def test_a_second_run_translates_and_compiles_nothing(self):
        with tempfile.TemporaryDirectory(prefix='disk-runs-') as temp:
            tmp = Path(temp)
            fixture = test_pass_store.build(tmp)
            if fixture is None:
                self.skipTest('host Mesa, dxil-spirv or projection inputs not available')
            views = {}
            for name in ('l1_root_views', 'pixel_root_views'):
                views.update(json.loads((ROOT / f'tests/data/{name}.json').read_text())['root_views'])
            programs = sorted((ROOT / 'tests/fixtures/dxil/conv-probe').glob('*.dxil'))
            capture = local_tree('experiments', 'EXP2070-shader-capture', 'evidence', 'EXP2070', 'capture')
            if capture:
                programs += sorted(capture.glob('*.bin'))[::12]
            programs = [f'{p},{views[p.name]}' if p.name in views else str(p)
                        for p in {p.read_bytes(): p for p in programs}.values()] + ['empty-fs']

            kinds = []

            def run(**env):
                r = subprocess.run([str(fixture), '--disk', str(tmp / 'store'), *programs], capture_output=True, text=True,
                                   env={**os.environ, **env})
                self.assertEqual(r.returncode, 0, r.stdout[-800:] + r.stderr[-800:])
                lines = r.stdout.splitlines()
                words = lines[-1].split()
                kinds.append([dict(zip(w[2::2], map(int, w[3::2]))) for w in map(str.split, lines) if w and w[0] == 'KIND'])
                return [l for l in lines if l.endswith(' DISK')], {words[i]: int(words[i + 1]) for i in (1, 3, 5, 7, 13, 15)}
            first, a = run()
            second, b = run()
            third, c = run(APPLE_AGX_D3D12_PASS_CACHE_CHECK='1')  # each record from the disk against the passes
            self.assertEqual((first, 0), (third, c['differ']))
            self.assertGreater(c['late'], len(first) - 10)
            self.assertEqual((b['late'], b['differ']), (0, 0))
            self.assertGreater(len(first), 30)
            self.assertEqual(first, second)
            self.assertEqual((a['bad'], b['bad'], b['stores']), (0, 0, 0))
            self.assertGreater(a['stores'], 2 * len(first))  # the translation, the passes, the native code
            self.assertLess(a['hits'], 10)  # programs whose NIR is another's
            self.assertEqual(b['gets'] - b['hits'], sum(1 for p in programs) - len(first))  # programs the translators refuse
            # Without the kind that holds NIR, on the same store (it has those entries): none is asked for (kept_get checks
            # the kind in the key too), the passes and the native code still come from it, and the shaders are the same.
            fourth, d = run(FIXTURE_KINDS='6')
            translation, passes, native = kinds[3]
            self.assertEqual((fourth, set(translation.values())), (first, {0}))
            self.assertEqual((d['bad'], d['stores'], d['late'], d['differ']), (0, 0, 0, 0))
            for kind, all_kinds in zip((passes, native), kinds[1][1:]):
                self.assertEqual(kind, all_kinds)
                self.assertEqual(kind['gets'], kind['hits'])
                self.assertGreater(kind['read'], 0)
            # and filled without it: no such entry is stored
            (tmp / 'store').unlink()
            run(FIXTURE_KINDS='6')
            self.assertEqual(set(kinds[4][0].values()), {0})
            self.assertGreater(kinds[4][1]['stores'], len(first) - 10)
            self.assertEqual(run(FIXTURE_KINDS='6')[0], first)
            self.assertEqual((kinds[5][1]['stores'], kinds[5][2]['stores']), (0, 0))


if __name__ == '__main__':
    unittest.main()
