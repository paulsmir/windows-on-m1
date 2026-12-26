"""The D3D12 owner keeps shader translations for the life of the process.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A stored translation that
compiles differently from a fresh one, a key that misses an input of the
translators (a wrong shader on screen), a damaged entry that reaches
nir_deserialize, and a store that grows without a bound.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_dxbc_to_nir import local_tree, host_flags, ROOT, DXBC, HOST_LIBS, CXX_RUNTIME, BREW_LINK
from test_dxil_to_nir import DXIL, FIXTURES, MESA_LIBS

CACHE = DXBC / 'dxbc_translation_cache.c'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'


def switches():
    names = set()
    for source in [*DXBC.glob('*.c'), *DXIL.glob('*.c'), *DXIL.glob('*.cpp')]:
        if source != CACHE:
            names |= set(re.findall(r'getenv\("(\w+)"\)', source.read_text()))
    return names


class TranslationCache(unittest.TestCase):
    def test_every_translator_switch_is_in_the_key(self):
        listed = re.search(r'translator_switches\[\] = \{(.*?)\};', CACHE.read_text(), re.S).group(1)
        self.assertGreaterEqual(len(switches()), 7)
        self.assertEqual(switches() - set(re.findall(r'"(\w+)"', listed)), set())

    def test_owner_reads_the_store_with_the_limits_it_translates_with(self):
        source = OWNER.read_text()
        body = source[source.index('static struct nir_shader *translate_shader('):]
        body = body[:body.index('\n}\n')]
        self.assertIn('if (dxil) input.limits = dxil_binding_limits();', body)
        self.assertIn('input.limits = dxbc_binding_limits();', body)
        self.assertLess(body.index('dxbc_translation_cache_get'), body.index('translate_shader_now('))
        self.assertIn('if (nir && cached) dxbc_translation_cache_put(&input, nir, bindings);', body)
        # nothing else may translate behind the store's back
        self.assertEqual(source.count('translate_shader_now('), 2)

    def test_store_on_real_programs(self):
        build, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
        spirv, archives = local_tree('reference', 'dxil-spirv'), local_tree('dxil-work', 'build-dxil-spirv')
        if not build or not mesa or not spirv or not archives:
            self.skipTest('host Mesa or dxil-spirv build not available')
        with tempfile.TemporaryDirectory(prefix='translation-cache-') as temp:
            tmp = Path(temp)
            subprocess.run(['clang++', '-std=c++17', '-c', '-I', str(spirv), str(DXIL / 'agx_dxil_checked.cpp'),
                            '-o', str(tmp / 'checked.o')], check=True, capture_output=True)
            dlibs = [str(p) for p in sorted(archives.glob('*.a'))]
            built = subprocess.run(
                ['clang', '-std=c11', '-Werror=implicit-function-declaration', *host_flags(build),
                 '-I', str(build / 'src/asahi'), '-I', str(mesa / 'src/asahi'), '-I', str(mesa / 'src'),
                 '-I', str(build / 'src'), '-I', str(mesa / 'src/compiler/nir'), '-I', str(DXBC), '-I', str(DXIL),
                 '-I', str(spirv), str(ROOT / 'tests/translation_cache_fixture.c'), str(CACHE),
                 str(ROOT / 'drivers/apple-agx/mesa/winsys/agx_win32_disk_cache.c'),
                 str(DXIL / 'agx_dxil_to_nir.c'), str(DXIL / 'agx_dxil_program.c'), str(DXBC / 'dxbc_to_nir.c'),
                 str(DXBC / 'dxbc_parse.c'), str(DXBC / 'dxbc_minmax.c'), str(tmp / 'checked.o'),
                 '-o', str(tmp / 'fixture'), *[str(build / p) for p in MESA_LIBS], *dlibs, *dlibs,
                 '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread', *HOST_LIBS, CXX_RUNTIME, *BREW_LINK,
                 '-lSPIRV-Tools-shared'], capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-3000:])
            programs = sorted(FIXTURES.glob('*.dxil')) + sorted((FIXTURES.parent / 'conv-probe').glob('*.dxil'))
            programs = list({p.read_bytes(): p for p in programs}.values())  # each program once
            self.assertGreaterEqual(len(programs), 60)
            run = subprocess.run([str(tmp / 'fixture'), *map(str, programs)], capture_output=True, text=True, timeout=110,
                                 env={**os.environ, 'FIXTURE_SWITCHES': ' '.join(sorted(switches()))})
            self.assertEqual(run.returncode, 0, run.stdout[-500:] + run.stderr[-2000:])
            self.assertIn('TRANSLATION CACHE OK', run.stdout)


if __name__ == '__main__':
    unittest.main()
