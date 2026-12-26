#!/usr/bin/env python3
"""The USB-C port driver without Windows: port core against its model."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TYPEC = ROOT / 'drivers' / 'apple-typec'
COMMON = ROOT / 'drivers' / 'apple-extdisplay' / 'common'
STRICT = ['-std=c11', '-g', '-O1', '-fsanitize=address,undefined',
          '-fno-sanitize-recover=all', '-Wall', '-Wextra', '-Wpedantic', '-Wconversion',
          '-Wsign-conversion', '-Wshadow', '-Werror']


def run(name, sources, includes):
    with tempfile.TemporaryDirectory() as d:
        exe = Path(d) / name
        subprocess.run(['cc', *STRICT, *(f'-I{i}' for i in includes), '-o', str(exe),
                        *map(str, sources)], check=True)
        return subprocess.run([str(exe)], capture_output=True, text=True)


class PortTests(unittest.TestCase):
    def test_port_core_against_model(self):
        r = run('port', [ROOT / 'tests' / 'atc_port_model_test.c', TYPEC / 'core' / 'atc_port.c',
                         COMMON / 'src' / 'axd_hpm.c', COMMON / 'src' / 'axd_altmode.c',
                         COMMON / 'src' / 'axd_dptx.c'],
                [TYPEC / 'core', COMMON / 'include'])
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        self.assertTrue(r.stdout.endswith('OK\n'))


if __name__ == '__main__':
    unittest.main()
