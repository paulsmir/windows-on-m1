"""M2 fold gate: our folded compile checked against our unfolded compile by the K48 output gate.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The address fold (winsys/agx_win32_address_fold.h) must not change any result: the architect requires byte-exact
outputs (PASS_EXACT or PASS_SORTED) of GravityMark k48, k49 and traversal folded against unfolded. The AGXR blob path
cannot carry our own binary (our preamble sits after main, our constants live in rodata the swap zeroes), so the
diagnostic build gains a gate mode with no blob, APPLE_AGX_D3D12_FOLD_GATE=<16 hex hash>:<nth>:<dir>: the named
shader's pipeline is compiled with the fold forced off, the shadow with it forced on, on the compiling thread, whatever
APPLE_AGX_D3D_ADDRESS_FOLD says. Invariants:
  - the projected glue takes the thread's override before the environment (off for ours, on for the shadow, the
    environment otherwise) and writes measure-d3d12-fold-gate only under an override, with the kept binary's fnv;
  - the override, the receipt and the gate mode exist only under APPLE_AGX_D3D12_SHADER_REPLACE_BUILD: the
    standing text of agx_state.c, agx_d3d12_windows.cpp and agx_d3d12_ddi.cpp calls the production fold unchanged,
    and agx_diag_absent.py lists the new markers so a standing package proves them absent;
  - ours and the shadow are two create_compute_state calls (two compute states, two compiles: no variant shared);
  - the verdict is INCONCLUSIVE when the shadow's fold was not kept (the gate would compare our binary with itself),
    PASS_EXACT / PASS_SORTED pass, PASS_FLOAT is FOLD_GATE STOP, FAIL fails.
The gate file path itself is the K48 gate's (agx_d3d12_k48_gate.h, unchanged): tests/host/k48_gate_host.cpp and
test_agx_k48_gate_host.py cover it; this mode changes only which pipeline the shadow is.
"""
import contextlib
import io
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
import agx_diag_absent  # noqa: E402
import agx_fold_gate as fg  # noqa: E402
from test_agx_k48_gate import build, build_overlap  # noqa: E402
from test_agx_shader_replace import Wiring, ifdef_spans, inside  # noqa: E402
from test_d3d10_shader_fields_init import function_body, project  # noqa: E402
from test_dxbc_to_nir import host_flags, local_tree  # noqa: E402

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
WINDOWS_CPP = WINSYS / 'agx_d3d12_windows.cpp'
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
TAG = 0x97efffb3  # the low half of a8260e4297efffb3 (the gate files of test_agx_k48_gate carry it)
META = 'hr=0x00000000 pid=1 tid=1 session=1 qpc=1'


def log_lines(*rows):
    """measure-d3d12-fold-gate receipts (mode, result, fnv, bytes, instrs) of the k48 tag"""
    return [f'{fg.RECEIPT} {META} a8260e42 {TAG:08x} {m:08x} {r:08x} {f:08x} {b:08x} {i:08x}' for m, r, f, b, i in rows]


OURS = (1, 0, 0xa504c537, 5666, 801)
SHADOW = (2, 1, 0x6902bdfe, 5770, 789)


def definition(text, name):
    """the body of the function definition name(...) { ... } (not only at a line start)"""
    m = re.search(r'\b' + name + r'\([^;{]*\)\s*\{', text)
    start, depth, pos = m.end() - 1, 1, m.end()
    while depth:
        depth += {'{': 1, '}': -1}.get(text[pos], 0)
        pos += 1
    return text[start:pos]


def strip_diag(text):
    """the text with every #ifdef APPLE_AGX_D3D12_SHADER_REPLACE_BUILD span removed (the standing build)"""
    for a, b in sorted(ifdef_spans(text, Wiring.D), reverse=True):
        end = b + 1 if text[b:b + 1] == '\n' else b
        text = text[:a] + text[end:]
    return text


class Verdict(unittest.TestCase):
    def v(self, gate_file, rows):
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / 'umd.log'
            log.write_text('\n'.join(log_lines(*rows)) + '\n')
            out = io.StringIO()
            return fg.verdict(gate_file, str(log), out=out), out.getvalue()

    def test_exact_and_sorted_pass(self):
        r, o = self.v(build(), [OURS, SHADOW])
        self.assertEqual(r, 'PASS_EXACT', o)
        self.assertIn('FOLD_GATE_COMPILE ours tag 97efffb3 fold-result 0 fnv a504c537 bytes 5666 instrs 801', o)
        self.assertIn('FOLD_GATE_COMPILE shadow tag 97efffb3 fold-result 1 fnv 6902bdfe bytes 5770 instrs 789', o)
        r, o = self.v(build(order_c=[5, 3, 1, 0, 2, 4]), [OURS, SHADOW])
        self.assertEqual(r, 'PASS_SORTED', o)
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(fg.main([build(), '--log', '/nonexistent']), 1)

    def test_pass_float_is_a_stop(self):
        r, o = self.v(build_overlap(c_word8_ulp=3), [OURS, SHADOW])
        self.assertEqual(r, 'STOP', o)
        self.assertIn('FOLD_GATE STOP (PASS_FLOAT: the fold moved float results)', o)

    def test_fail_fails(self):
        r, o = self.v(build(order_c=[1, 0, 2, 3, 4, 5], tamper=(1, 3)), [OURS, SHADOW])
        self.assertEqual(r, 'FAIL', o)

    def test_fold_not_kept_is_inconclusive(self):
        for result in (0, 2):
            with self.subTest(result=result):
                r, o = self.v(build(), [OURS, (2, result, 0xa504c537, 5666, 801)])
                self.assertEqual(r, 'INCONCLUSIVE', o)
                self.assertIn('FOLD_GATE_VERDICT INCONCLUSIVE (fold not kept)', o)

    def test_missing_or_ambiguous_receipts_are_inconclusive(self):
        cases = {
            'receipt for shadow': [OURS],
            'receipt for ours': [SHADOW],
            'shadow receipts name different binaries': [OURS, SHADOW, (2, 1, 0x12345678, 5770, 789)],
            'ours not compiled unfolded': [(1, 1, 0xa504c537, 5666, 801), SHADOW],
            'shadow binary equals ours': [OURS, (2, 1, 0xa504c537, 5666, 789)],
        }
        for why, rows in cases.items():
            with self.subTest(why=why):
                r, o = self.v(build(), rows)
                self.assertEqual(r, 'INCONCLUSIVE', o)
                self.assertIn(why, o)

    def test_receipts_of_another_shader_do_not_count(self):
        with tempfile.TemporaryDirectory() as d:
            log = Path(d) / 'umd.log'
            log.write_text('\n'.join(l.replace(f'{TAG:08x}', '11111111') for l in log_lines(OURS, SHADOW)) + '\n')
            out = io.StringIO()
            self.assertEqual(fg.verdict(build(), str(log), out=out), 'INCONCLUSIVE')
            self.assertIn('no measure-d3d12-fold-gate receipt for ours', out.getvalue())


class Glue(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        build_tree = local_tree('accelerated-desktop-ad03', 'mesa-build')
        mesa = local_tree('reference', 'mesa')
        if not build_tree or not mesa:
            raise unittest.SkipTest('host Mesa / reference trees not available')
        tmp = tempfile.TemporaryDirectory(prefix='fold-gate-')
        cls.addClassCleanup(tmp.cleanup)
        out = project(Path(tmp.name) / 'out')
        if out is None:
            raise unittest.SkipTest('reference Mesa tree not available')
        cls.state = (out / 'src/gallium/drivers/asahi/agx_state.c').read_text()
        start = cls.state.index('/* agx_d3d12_windows.cpp: this thread\'s address-fold override')
        end = cls.state.index('#endif', start)
        (Path(tmp.name) / 'fold_gate_glue.inc').write_text(cls.state[start:end])
        exe = Path(tmp.name) / 'fold_gate_glue_fixture'
        built = subprocess.run(['clang', '-std=c11', '-Werror=implicit-function-declaration', '-Wall',
                                '-Wno-unused-function', '-DAPPLE_AGX_D3D12_SHADER_REPLACE_BUILD',
                                *host_flags(build_tree), '-I', str(build_tree / 'src/asahi'),
                                '-I', str(mesa / 'src/asahi'), '-I', str(WINSYS), '-I', tmp.name,
                                str(HERE / 'fold_gate_glue_fixture.c'), '-o', str(exe)],
                               capture_output=True, text=True)
        if built.returncode:
            raise AssertionError('glue fixture build failed:\n' + built.stderr[-4000:])
        run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
        if run.returncode:
            raise AssertionError(run.stdout + run.stderr)
        cls.rows = {l.split()[0]: l.split(None, 1)[1] for l in run.stdout.splitlines()}

    def test_override_wins_over_the_environment(self):
        self.assertEqual(self.rows, {
            'env_default': 'enabled 1 result 1 rewrites 38 receipt none',
            'env_off': 'enabled 0 result 0 rewrites 0 receipt none',
            'ours_off_env_default': 'enabled 0 result 0 rewrites 0 receipt 1 0 ' + self.fnv(0x0f) + ' 8 801',
            'ours_off_env_on': 'enabled 0 result 0 rewrites 0 receipt 1 0 ' + self.fnv(0x0f) + ' 8 801',
            'shadow_on_env_default': 'enabled 1 result 1 rewrites 38 receipt 2 1 ' + self.fnv(0xf1) + ' 8 789',
            'shadow_on_env_off': 'enabled 1 result 1 rewrites 38 receipt 2 1 ' + self.fnv(0xf1) + ' 8 789',
        })

    @staticmethod
    def fnv(first):
        h = 2166136261
        for byte in bytes([first, 2, 3, 4, 5, 6, 7, 8]):
            h = ((h ^ byte) * 16777619) & 0xffffffff
        return f'{h:08x}'

    def test_glue_is_diagnostic_only_and_production_text_is_unchanged(self):
        for needle in ('agx_win32_fold_gate_mode', 'agx_win32_fold_gate_receipt', 'agx_win32_fold_gate_compile',
                       'agx_win32_compile_address_fold_mode'):
            with self.subTest(needle=needle):
                self.assertTrue(inside(self.state, needle, Wiring.D), needle)
        standing = strip_diag(self.state)
        self.assertNotIn('fold_gate', standing)
        self.assertNotIn('#define agx_win32_compile_address_fold', standing)
        body = function_body(standing, 'agx_compile_nir')
        self.assertEqual(body.count('agx_win32_compile_address_fold(nir, &key, &compiled->b, NULL);'), 1)
        # the macro is defined before agx_compile_nir, so it routes exactly that call in the diagnostic build
        self.assertLess(self.state.index('#define agx_win32_compile_address_fold agx_win32_fold_gate_compile'),
                        self.state.index('\nagx_compile_nir('))


class Sources(unittest.TestCase):
    def test_gate_mode_is_diagnostic_only(self):
        windows = WINDOWS_CPP.read_text()
        for needle in ('APPLE_AGX_D3D12_FOLD_GATE', 't_fold_gate_mode', 'g_fold_gate', 'AgxD3d12OwnerFoldGate',
                       'measure-d3d12-fold-gate', 'agx_win32_fold_gate_mode'):
            with self.subTest(file='agx_d3d12_windows.cpp', needle=needle):
                self.assertTrue(inside(windows, needle, Wiring.D), needle)
        ddi = DDI.read_text()
        for needle in ('AgxD3d12OwnerFoldGate', 'fold_gate'):
            with self.subTest(file='agx_d3d12_ddi.cpp', needle=needle):
                self.assertTrue(inside(ddi, needle, Wiring.D), needle)
        self.assertNotIn('fold_gate', strip_diag(ddi).lower())

    def test_ours_off_shadow_on_as_two_compute_states(self):
        body = definition(DDI.read_text(), 'CompileCompute')
        body = body[body.index('RootViews(root, &pso->root_views);'):]  # the root-signature path (the gate's)
        off = body.index('AgxD3d12OwnerFoldGateMode(1);')
        ours = body.index('&pso->compute)')
        reset = body.index('if (fold_gate) AgxD3d12OwnerFoldGateMode(0);')
        on = body.index('if (fold_gate) AgxD3d12OwnerFoldGateMode(2);')
        shadow = body.index('&pso->shadow)')
        self.assertTrue(off < ours < reset < on < shadow, 'override order around the two compiles')
        self.assertRegex(body[shadow:], r'if \(fold_gate\) AgxD3d12OwnerFoldGateMode\(0\);')
        # both go through AgxD3d12OwnerCreateComputeRoot -> create_compute_state: a new compute state per call
        windows = WINDOWS_CPP.read_text()
        flags = definition(windows, 'AgxD3d12OwnerCreateComputeFlags')
        self.assertIn('compute->State = pipe->create_compute_state(pipe, &state);', flags)

    def test_gate_reuses_the_k48_machinery_without_a_blob(self):
        windows = WINDOWS_CPP.read_text()
        gate = definition(windows, 'AgxD3d12OwnerShaderReplaceGate')
        self.assertIn('!(g_shader_replace_data || g_fold_gate)', gate)
        lookup = definition(windows, 'agx_win32_shader_replace_lookup')
        self.assertRegex(lookup, r'if \(g_fold_gate \|\| !g_shader_replace_data')

    def test_standing_packages_prove_the_markers_absent(self):
        markers = agx_diag_absent.FEATURES['k48-replace']
        self.assertIn(b'APPLE_AGX_D3D12_FOLD_GATE', markers)
        self.assertIn(b'measure-d3d12-fold-gate', markers)


if __name__ == '__main__':
    unittest.main()
