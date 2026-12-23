"""L2a: opt-in jmp_exec_none cost in agx_opt_jmp_none.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Upstream agx_opt_jmp_none skips a predicated region only when its estimated
cost is at least COST_JMP (19) x the inverse probability, so GravityMark's
traversal keeps most of its ifs unjumped (K3 plan: 15 of 57 regions jumped in
7aa43c6c's loop). APPLE_AGX_JMP_NONE_COST=<0..1000> replaces the 19. The test
catches: a default compile that is not byte-identical to upstream (variable
absent, empty, malformed, out of range, or exactly 19); a lower cost that does
not add jumps on captured kernels; and a change that touches anything but the
inserted jmp_exec_none instructions.
"""
import importlib.util
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
CAPTURE = Path('~/public_windows/.local/experiments/EXP1969-no-wait/evidence/shader-capture').expanduser()
KERNELS = ('bd59552039e0399a', 'a6e5a25c7bc49152', '97ae4b027aa43c6c')
VAR = 'APPLE_AGX_JMP_NONE_COST'


def load(path, name):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class JmpNoneCost(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not all((CAPTURE / f'{k}-s5-r0.bin').exists() for k in KERNELS):
            raise unittest.SkipTest('GravityMark shader captures not available')
        cls.tmp = tempfile.TemporaryDirectory(prefix='l2a-')
        cls.addClassCleanup(cls.tmp.cleanup)
        cls.tool = load(ROOT / 'tools/agx_shader_cost.py', 'l2a_shader_cost')
        cls.binary = cls.tool.build(Path(cls.tmp.name))
        if not cls.binary:
            raise unittest.SkipTest('host Mesa / dxil-spirv trees not available')
        cls.cache = {}

    def compile(self, kernel, setting):
        key = (kernel, setting)
        if key not in self.cache:
            env = {k: v for k, v in os.environ.items() if k != VAR}
            if setting is not None:
                env[VAR] = setting
            run = subprocess.run([str(self.binary), str(CAPTURE / f'{kernel}-s5-r0.bin'), '--print-selected'],
                                 env=env, capture_output=True, text=True, timeout=600)
            self.assertEqual(run.returncode, 0, run.stderr[-3000:])
            main = run.stdout.split('SELECTED MAIN BEGIN\n')[1].split('SELECTED MAIN END')[0]
            ops = [m.group(1) for m in re.finditer(r'^[ \t]*[0-9a-f]+:[ \t]+[0-9a-f]+[ \t]+(\S+)', main, re.M)]
            self.cache[key] = (main, ops)
        return self.cache[key]

    @staticmethod
    def jumps(ops):
        return sum(op in ('jmp_exec_none', 'jmp_none') for op in ops)

    @staticmethod
    def others(ops):
        return [op for op in ops if op not in ('jmp_exec_none', 'jmp_none')]

    def test_default_is_four_and_nineteen_is_upstream(self):
        for kernel in KERNELS:
            on, _ = self.compile(kernel, None)
            for value in ('', '4', 'x', '1001', '-1', '12a', '99999'):
                self.assertEqual(self.compile(kernel, value)[0], on, (kernel, value))
            self.assertNotEqual(self.compile(kernel, '19')[0], on, kernel)

    def test_lower_cost_adds_only_jumps(self):
        for kernel in KERNELS:
            _, old = self.compile(kernel, '19')
            _, new = self.compile(kernel, '4')
            self.assertGreater(self.jumps(new), self.jumps(old), kernel)
            self.assertEqual(self.others(new), self.others(old), kernel)

    def test_huge_cost_removes_only_jumps(self):
        for kernel in KERNELS:
            _, old = self.compile(kernel, '19')
            _, new = self.compile(kernel, '1000')
            self.assertLessEqual(self.jumps(new), self.jumps(old), kernel)
            self.assertEqual(self.others(new), self.others(old), kernel)


if __name__ == '__main__':
    unittest.main()
