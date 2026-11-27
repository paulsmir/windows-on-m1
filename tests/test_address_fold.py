"""M2: shift-scaled buffer offsets fold into the AGX load's scaled index.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The D3D frontends emit structured-buffer offsets as amul(ishl(x, #b), #c)
and amul(iadd(ishl(x, #b), #k), #c).  Asahi's agx_nir_lower_address fuses
amul(b, 2^s) into a load's scaled index with b = ishl(x, ...), so every such
load kept a separate shift (`iadd r, 0, x, lsl 2`): GravityMark
a8260e4297efffb3 compiled six of them feeding loads, with 50 of its 79
device accesses carrying the scale.  The invariants:
  - the rewrite rules of winsys/agx_win32_address_fold.h store to the same
    address as the unfolded shader at every sampled x whose true byte offset
    is below 2^32, and refuse the shapes where that is not by construction
    (a negative or >= 2^31 constant, c << b past 32 bits, a shift by a
    value, a peel off a base that is not a uniform);
  - the never-worse comparison keeps the folded binary only when it is no
    worse in threads per core, scratch, spills + fills and instructions and
    better in threads or instructions, and its preamble grows by no more
    than the main instructions it saves per workgroup (instructions saved x
    32-lane SIMD groups: safe if the preamble runs once per workgroup);
    9aa3f9aaf71c9106 (+175 preamble for 36 saved in 32-thread groups) keeps
    the unfolded binary;
  - only values that feed a device-memory address are rewritten: a shift
    used as a stored value, or shared-memory index math (cf9f8a3ef17a16d1),
    is not a candidate and compiles once;
  - the D3D compute compile of the projected Gallium driver (agx_compile_nir)
    goes through agx_win32_compile_address_fold; GL contexts, internal
    kernels and other stages keep agx_compile_shader_nir;
  - in the production compile, a8260e4297efffb3 loses its six pure-shift
    sites (71 scaled accesses), 801 -> 789 instructions at the same 127
    GPRs / 832 threads; 6cf11e8ab1db88bf and 97ae4b027aa43c6c lose
    instructions at unchanged occupancy; APPLE_AGX_D3D_ADDRESS_FOLD=0
    reproduces the earlier binaries;
  - over the EXP2070 GravityMark capture set no shader gets fewer threads,
    more instructions, more scratch or more spills.
The captures are evidence outside the repository (.local/experiments): the
tests that need them skip with that reason when absent.
"""
import json
import os
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / 'tools'))
import agx_shader_cost as tool  # noqa: E402
from test_d3d10_shader_fields_init import function_body, project  # noqa: E402
from test_dxbc_to_nir import host_flags, local_tree  # noqa: E402

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
FIXTURE = HERE / 'address_fold_fixture.c'
CAPTURE = local_tree('experiments', 'EXP1969-no-wait', 'evidence', 'shader-capture')
CORPUS = local_tree('experiments', 'EXP2070-shader-capture', 'evidence', 'EXP2070')
GM = {  # hash: (root UAV mask, root CBV mask)
    'a8260e4297efffb3': (0x1f, 0x3),
    '6cf11e8ab1db88bf': (0x1f, 0x3),
    '97ae4b027aa43c6c': (0x7f, 0x3),
}


def forms(stdout):
    """Device accesses of the selected main program: pure-shift ALU sites
    (`iadd r, 0, x, lsl s`), accesses, accesses with a scaled index."""
    main = stdout.split('SELECTED MAIN BEGIN')[1].split('SELECTED MAIN END')[0]
    ops = [re.sub(r'^\s*[0-9a-f]+:\s+[0-9a-f]+\s+', '', line).strip()
           for line in main.splitlines() if re.match(r'^\s*[0-9a-f]+:', line)]
    pure = [o for o in ops if re.match(r'iadd\s+\$?r\d+(\.cache)?, 0, r\d+(\.\w+)?, lsl [1-4]$', o)]
    mem = [o for o in ops if re.match(r'(load|store)\s', o)]
    return dict(pure_shift=len(pure), mem=len(mem), mem_lsl=sum(bool(re.search(r', lsl [1-4],', o)) for o in mem))


class Rules(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        mesa = local_tree('reference', 'mesa')
        if not build or not mesa:
            raise unittest.SkipTest('host Mesa build not available')
        tmp = tempfile.TemporaryDirectory(prefix='address-fold-')
        cls.addClassCleanup(tmp.cleanup)
        binary = Path(tmp.name) / 'address_fold_fixture'
        libs = [build / p for p in (
            'src/asahi/compiler/libasahi_compiler.a', 'src/asahi/isa/libagx2_disasm.a',
            'src/asahi/layout/libasahi_layout.a', 'src/compiler/nir/libnir.a', 'src/compiler/libcompiler.a',
            'src/util/libmesa_util.a', 'src/util/libmesa_util_simd.a', 'src/c11/impl/libmesa_util_c11.a',
            'src/util/blake3/libblake3.a')]
        built = subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Werror=implicit-function-declaration',
                                *host_flags(build), '-I', str(build / 'src/asahi'), '-I', str(mesa / 'src/asahi'),
                                '-I', str(WINSYS), str(FIXTURE), '-o', str(binary), *map(str, libs),
                                '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread'],
                               capture_output=True, text=True)
        if built.returncode:
            raise AssertionError('fixture build failed:\n' + built.stderr[-4000:])
        run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=120)
        if run.returncode:
            raise AssertionError('fixture failed:\n' + run.stdout + run.stderr[-4000:])
        cls.lines = run.stdout.splitlines()

    def case(self, name):
        line = next((l for l in self.lines if l.startswith(name + ' rewrites ')), None)
        self.assertIsNotNone(line, name)
        m = re.match(r'\S+ rewrites (\d+) form (\S+)\s+equal (\d+)/(\d+)$', line)
        return int(m.group(1)), m.group(2), int(m.group(3)), int(m.group(4))

    def test_folds_are_exact_in_the_domain(self):
        expected = {
            'shl': (1, 'iadd(U,u2u64(amul(x,16)))'),
            'add_shl': (2, 'iadd(iadd(U,112),u2u64(amul(x,64)))'),
            'add_shl_commuted': (2, 'iadd(iadd(U,112),u2u64(amul(x,128)))'),
            'peel': (1, 'iadd(iadd(U,12),u2u64(amul(x,16)))'),
            'shared_shift': (1, 'iadd(U,u2u64(amul(x,16)))'),
        }
        for name, (rewrites, form) in expected.items():
            with self.subTest(case=name):
                got_rewrites, got_form, equal, samples = self.case(name)
                self.assertEqual((got_rewrites, got_form), (rewrites, form))
                self.assertEqual(equal, samples)

    def test_shapes_that_could_wrap_are_refused(self):
        for name in ('peel_non_uniform_base', 'negative_k', 'big_k', 'scale_overflow', 'variable_shift',
                     'not_an_address'):
            with self.subTest(case=name):
                rewrites, _, equal, samples = self.case(name)
                self.assertEqual(rewrites, 0)
                self.assertEqual(equal, samples)

    def test_never_worse_comparison(self):
        better = dict(l.split()[1:] for l in self.lines if l.startswith('better '))
        self.assertEqual(better, {
            'fewer_instrs': '1', 'more_threads': '1', 'fewer_threads_fewer_instrs': '0', 'equal': '0',
            'more_instrs': '0', 'more_scratch': '0', 'more_spills': '0',
            'preamble_within_bound': '1', 'preamble_at_bound': '1', 'preamble_past_bound': '0',
            'preamble_one_group': '0', 'preamble_shrinks': '1'})


class Projection(unittest.TestCase):
    def test_d3d_compute_compiles_through_the_fold(self):
        with tempfile.TemporaryDirectory(prefix='address-fold-projection-') as tmp:
            out = project(Path(tmp) / 'out')
            if out is None:
                self.skipTest('reference Mesa tree not available')
            state = (out / 'src/gallium/drivers/asahi/agx_state.c').read_text()
        self.assertIn('#include "agx_win32_address_fold.h"', state)
        body = function_body(state, 'agx_compile_nir')
        call = re.search(r'const AGX_WIN32_ASAHI_BACKEND \*(\w+) = dev->windows_private;\s+'
                         r'if \(\1 && \1->D3dRobustness && !internal_kernel &&\s+'
                         r'nir->info\.stage == MESA_SHADER_COMPUTE\)\s+'
                         r'agx_win32_compile_address_fold\(nir, &key, &compiled->b, NULL\);\s+'
                         r'else\s+agx_compile_shader_nir\(nir, &key, &compiled->b\);', body)
        self.assertTrue(call, 'agx_compile_nir does not gate the fold on a D3D compute compile')
        self.assertEqual(body.count('agx_compile_shader_nir('), 1)
        self.assertEqual(state.count('agx_win32_compile_address_fold('), 1)


class Production(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory(prefix='address-fold-cost-')
        cls.addClassCleanup(tmp.cleanup)
        cls.binary = tool.build(Path(tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')

    def compile(self, blob, uav, cbv, fold):
        env = {**os.environ, 'APPLE_AGX_D3D_ADDRESS_FOLD': fold}
        r = subprocess.run([str(self.binary), str(blob), '--production', f'--root-views={uav:x},{cbv:x}',
                            '--soft-fault-loads', '--print-selected'], capture_output=True, text=True,
                           timeout=600, env=env)
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        line = next(l for l in r.stdout.splitlines() if l.startswith('COST '))
        cost = {k: (int(v) if v.isdigit() else v) for k, v in re.findall(r'([a-z-]+) (\S+)', line[5:])}
        self.assertEqual(cost['shape'], 'production')
        cost.update(forms(r.stdout))
        return cost

    def gm(self, h):
        blob = CAPTURE / f'{h}-s5-r0.bin' if CAPTURE else None
        if not blob or not blob.exists():
            self.skipTest(f'GravityMark capture {h} is not in the repository and not under .local/experiments')
        uav, cbv = GM[h]
        return self.compile(blob, uav, cbv, '0'), self.compile(blob, uav, cbv, '1')

    def test_k48_pure_shift_sites_fold_into_the_loads(self):
        before, after = self.gm('a8260e4297efffb3')
        # unfolded: the guest's compile (measure-d3d12-shader-stats 801/127/832)
        self.assertEqual((before['pure_shift'], before['mem'], before['mem_lsl'], before['instrs'], before['gprs'],
                          before['threads'], before['binary-fnv']), (6, 79, 50, 801, 127, 832, 'a504c537'))
        self.assertEqual((after['pure_shift'], after['mem'], after['mem_lsl'], after['instrs'], after['gprs'],
                          after['threads']), (0, 79, 71, 789, 127, 832))
        self.assertEqual((before.get('address-fold'), after.get('address-fold')), (0, 1))

    def test_gm_kernels_keep_occupancy_and_lose_instructions(self):
        for h in GM:
            with self.subTest(shader=h):
                before, after = self.gm(h)
                self.assertGreaterEqual(after['threads'], before['threads'])
                self.assertLess(after['instrs'], before['instrs'])
                self.assertEqual(after['mem'], before['mem'])
                self.assertGreater(after['mem_lsl'], before['mem_lsl'])
                self.assertEqual(after['spills'] + after['fills'], before['spills'] + before['fills'])
                self.assertEqual(after.get('address-fold'), 1)

    def test_shared_memory_index_math_is_not_a_candidate(self):
        # cf9f8a3ef17a16d1: 449 shared loads, no device load; folded it compiled to 6791 instructions at 255 GPRs
        # (unfolded 4325 at 183). Only device-address values are rewritten, so it has no candidate: one compile.
        blob = CORPUS / 'capture' / 'cf9f8a3ef17a16d1-s5-r0.bin' if CORPUS else None
        if not blob or not blob.exists():
            self.skipTest('EXP2070 capture set not under .local/experiments')
        before, after = self.compile(blob, 0, 1, '0'), self.compile(blob, 0, 1, '1')  # gm2070a masks
        self.assertEqual((after.get('address-fold'), after.get('address-rewrites')), (0, 0))
        self.assertEqual(after['binary-fnv'], before['binary-fnv'])

    def test_preamble_growth_past_the_workgroup_saving_keeps_the_unfolded_binary(self):
        blob = CORPUS / 'capture' / '9aa3f9aaf71c9106-s5-r0.bin' if CORPUS else None
        if not blob or not blob.exists():
            self.skipTest('EXP2070 capture set not under .local/experiments')
        before, after = self.compile(blob, 0x3f, 0, '0'), self.compile(blob, 0x3f, 0, '1')  # gm2070a masks
        self.assertEqual(before['block'], '32x1x1')
        self.assertEqual(after.get('address-fold'), 2)
        self.assertEqual(after['binary-fnv'], before['binary-fnv'])

    def test_never_worse_over_the_capture_set(self):
        if not CORPUS or not (CORPUS / 'gm2070a-umd.log.gz').exists():
            self.skipTest('EXP2070 capture set not under .local/experiments')
        import gzip
        lines = gzip.open(CORPUS / 'gm2070a-umd.log.gz', 'rt', errors='replace').read().splitlines()
        views = {}
        for name, _, v in tool.receipts(lines, ('measure-d3d12-root-views',)):
            if len(v) >= 7 and v[0] == 5:
                views.setdefault(v[1], (0, 0) if v[6] == 2 else (v[3], v[2]))
        blobs = sorted((CORPUS / 'capture').glob('*-s5-r*.bin'))
        self.assertGreater(len(blobs), 100)
        kept = rejected = 0
        for blob in blobs:
            uav, cbv = views.get(int(blob.name[8:16], 16), (0, 0))
            before, after = self.compile(blob, uav, cbv, '0'), self.compile(blob, uav, cbv, '1')
            with self.subTest(shader=blob.name):
                self.assertGreaterEqual(after['threads'], before['threads'])
                self.assertLessEqual(after['instrs'], before['instrs'])
                self.assertLessEqual(after['scratch'], before['scratch'])
                self.assertLessEqual(after['spills'] + after['fills'], before['spills'] + before['fills'])
                if after['address-fold'] != 1:
                    self.assertEqual(after['binary-fnv'], before['binary-fnv'])
                else:
                    x, y, z = map(int, before['block'].split('x'))
                    self.assertLessEqual(after['preamble'] - before['preamble'],
                                         (before['instrs'] - after['instrs']) * -(-(x * y * z) // 32))
            kept += after['address-fold'] == 1
            rejected += after['address-fold'] == 2
        self.assertGreater(kept, 0)
        self.assertGreater(rejected, 0)


if __name__ == '__main__':
    unittest.main()
