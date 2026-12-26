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


def run(name, sources, includes, *args):
    with tempfile.TemporaryDirectory() as d:
        exe = Path(d) / name
        objects = []
        for n, source in enumerate(sources):
            objects.append(str(Path(d) / f'{n}.o'))
            # The PHY code is a port with the types of its origin (test_atcphy_port).
            flags = [f for f in STRICT if source.name != 'atcphy.c' or 'onversion' not in f]
            if source.name == 'atcphy.c':
                flags.append('-Wno-gnu-zero-variadic-macro-arguments')
            if source.name == 'own_port_test.c':  # Windows conventions: MSVC /W4 checks them
                flags = [f for f in flags if 'onversion' not in f and f not in
                         ('-Wpedantic', '-Wshadow')]
                flags += ['-Wno-unknown-pragmas', '-Wno-four-char-constants',
                          '-Wno-unused-function']
            subprocess.run(['cc', *flags, *(f'-I{i}' for i in includes), '-c', str(source),
                            '-o', objects[-1]], check=True)
        subprocess.run(['cc', '-fsanitize=address,undefined', '-o', str(exe), *objects],
                       check=True)
        return subprocess.run([str(exe), *args], capture_output=True, text=True)


class PortTests(unittest.TestCase):
    def test_port_core_against_model(self):
        r = run('port', [ROOT / 'tests' / 'atc_port_model_test.c', TYPEC / 'core' / 'atc_port.c',
                         COMMON / 'src' / 'axd_hpm.c', COMMON / 'src' / 'axd_altmode.c',
                         COMMON / 'src' / 'axd_dptx.c'],
                [TYPEC / 'core', COMMON / 'include'])
        self.assertEqual(r.returncode, 0, r.stderr[-2000:])
        self.assertTrue(r.stdout.endswith('OK\n'))

    HW = [ROOT / 'tests' / 'atc_hw_test.c', TYPEC / 'hw' / 'atc_hw.c', COMMON / 'src' / 'axd_hpm.c']
    HW_INCLUDES = [TYPEC / 'hw', COMMON / 'include']

    def test_registers(self):
        r = run('hw', self.HW, self.HW_INCLUDES)
        self.assertEqual((r.returncode, r.stdout), (0, 'OK\n'), r.stderr[-2000:])

    def test_same_writes_as_m1n1(self):
        with tempfile.TemporaryDirectory() as d:
            out = Path(d) / 'trace'
            r = run('hw', self.HW, self.HW_INCLUDES, str(out))
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            have = out.read_text().splitlines()
        fixture = ROOT / 'tests' / 'fixtures' / 'apple-typec' / 'hw-trace.txt'
        want = [x for x in fixture.read_text().splitlines() if not x.startswith('#')]
        self.assertGreater(len(want), 500)
        self.assertEqual(have, want)

    def test_table_and_backend(self):
        dcp = ROOT / 'drivers' / 'apple-dcp'
        r = run('backend', [ROOT / 'tests' / 'atc_backend_test.c', TYPEC / 'core' / 'atc_port.c',
                            TYPEC / 'hw' / 'atc_hw.c', TYPEC / 'hw' / 'atc_table.c',
                            TYPEC / 'hw' / 'atc_backend.c', TYPEC / 'phy' / 'atcphy.c',
                            dcp / 'core' / 'src' / 'dcp_dart.c', dcp / 'hw' / 'dcp_hw.c',
                            COMMON / 'src' / 'axd_hpm.c', COMMON / 'src' / 'axd_altmode.c',
                            COMMON / 'src' / 'axd_dptx.c'],
                [TYPEC / 'core', TYPEC / 'hw', TYPEC / 'phy', dcp / 'core' / 'include',
                 dcp / 'hw', COMMON / 'include'])
        self.assertEqual((r.returncode, r.stdout), (0, 'OK\n'), r.stderr[-2000:])

    def test_windows_part(self):
        """own_port.c with the real core and hardware code on a model of the kernel calls."""
        dcp = ROOT / 'drivers' / 'apple-dcp'
        r = run('own', [ROOT / 'tests' / 'own_port_test.c', TYPEC / 'core' / 'atc_port.c',
                        TYPEC / 'windows' / 'src' / 'apple_typec_logic.c',
                        TYPEC / 'hw' / 'atc_hw.c', TYPEC / 'hw' / 'atc_table.c',
                        TYPEC / 'hw' / 'atc_backend.c', TYPEC / 'phy' / 'atcphy.c',
                        dcp / 'core' / 'src' / 'dcp_dart.c', dcp / 'hw' / 'dcp_hw.c',
                        COMMON / 'src' / 'axd_hpm.c', COMMON / 'src' / 'axd_altmode.c',
                        COMMON / 'src' / 'axd_dptx.c'],
                [ROOT / 'tests' / 'nt_model', ROOT / 'tests', TYPEC / 'windows' / 'include',
                 TYPEC / 'core', TYPEC / 'hw', TYPEC / 'phy', dcp / 'core' / 'include',
                 dcp / 'hw', COMMON / 'include'])
        self.assertEqual((r.returncode, r.stdout), (0, 'OK\n'), r.stderr[-2000:])


if __name__ == '__main__':
    unittest.main()
