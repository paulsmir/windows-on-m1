#!/usr/bin/env python3
"""The Mu tree with the external monitor (E7): copies of the shared files, and its real DSDT and
GPU table in acpiexec.  Mu tree: J313_MU_TREE, else .local/mu-wt-tbx-e7 beside the repository."""
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

import tests.test_ext_acpi as acpi
import tests.test_ext_tables as tables

PLATFORM = 'Platform/MacBookAirMid2020Pkg'
DRIVER = 'Silicon/Apple/AppleSiliconPkg/Drivers/AppleExtDisplayTablesDxe'
STANDING = ('J313_ANS_NATIVE_ACPI', 'J313_ANS_DIRECT_ACPI', 'J313_KBD_BACKLIGHT_ACPI', 'AGX_MAILBOX_IRQ')
SWITCH = 'J313_EXT_DISPLAY_ACPI'


def mu_tree():
    named = os.environ.get('J313_MU_TREE')
    for path in [Path(named)] if named else [p / '.local/mu-wt-tbx-e7' for p in tables.ROOT.parents]:
        if (path / DRIVER).is_dir():
            return path
    return None


MU = mu_tree()


def source(name, defines, base=None):
    """As the build does it: ASL Include() first, then the preprocessor."""
    def text(path):
        return re.sub(r'^\s*Include\s*\("([^"]+)"\)\s*$', lambda m: text(path.parent / m[1]),
                      path.read_text(), flags=re.M)
    whole = text((base or MU / PLATFORM / 'AcpiTables') / name)
    whole = re.sub(r'^#include <.*>$', '', whole, flags=re.M)
    r = subprocess.run(['cc', '-E', '-P', '-x', 'c', *(f'-D{d}' for d in defines), '-'],
                       input=whole, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError(r.stderr)
    return r.stdout


@unittest.skipUnless(MU and tables.ADT and shutil.which('iasl') and shutil.which('acpiexec'),
                     'the Mu tree with the external monitor is not here')
class Mu(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.aml = {}
        for kind, defines in (('off', STANDING), ('on', STANDING + (SWITCH,))):
            for name in ('DSDT.asl', 'J313AppleAgxAbiAdmissionSsdt.asl'):
                cls.aml[kind, name] = cls.compile(f'{kind}{name[:4]}', source(name, defines))
        builder = tables.Builder(cls.temp.name)
        for mark in (0x54580100, 0x54580102):
            r, out = builder.run(tables.ADT.read_bytes(), mark, once=('once',))
            for kind in ('ssdt', 'none'):
                path = Path(cls.temp.name) / f'{kind}{mark:x}.aml'
                path.write_bytes(out[kind])
                cls.aml[mark, kind] = path

    @classmethod
    def compile(cls, name, text):
        path = Path(cls.temp.name) / (name + '.asl')
        path.write_text(text)
        r = subprocess.run(['iasl', '-p', name, path.name], cwd=cls.temp.name, capture_output=True, text=True)
        if r.returncode != 0:
            raise AssertionError(r.stdout[-3000:] + r.stderr[-1000:])
        return path.with_suffix('.aml')

    def test_copies(self):
        for path in sorted(tables.FIRMWARE.iterdir()):
            where = (PLATFORM + '/AcpiTables') if path.name.endswith('.asl.inc') else DRIVER + '/ExtTables'
            self.assertEqual((MU / where / path.name).read_bytes(), path.read_bytes(), path.name)

    def test_switch_is_off(self):
        text = (MU / PLATFORM / 'MacBookAirMid2020.dsc').read_text()
        self.assertEqual(re.findall(r'^\s*J313_EXT_DISPLAY\s*=\s*(\w+)', text, re.M), ['FALSE'])

    def test_off_has_no_trace(self):
        for name in ('DSDT.asl', 'J313AppleAgxAbiAdmissionSsdt.asl'):
            aml = self.aml['off', name].read_bytes()
            for word in (b'XTPO', b'XOWN', b'XPRS', b'XPWR', b'XADD', b'DRST', b'USB1'):
                self.assertNotIn(word, aml)

    def run_on(self, mark=None, kind='ssdt', which='on'):
        amls = [self.aml[which, 'DSDT.asl'], self.aml[which, 'J313AppleAgxAbiAdmissionSsdt.asl']]
        return acpi.Machine(self.temp.name, amls + ([self.aml[mark, kind]] if mark else []), 0xff)

    def test_devices(self):
        ask = ('\\_SB.XHC1._STA', '\\_SB.USB0._STA', '\\_SB.USB1._STA', '\\_SB.AGX0.DRST 1', '\\_SB.AGX0._CRS')
        before, = self.run_on(which='off')('\\_SB.AGX0._CRS')
        for mark, kind, want, more in ((None, None, [0xf, 0, 0, 0], 0), (0x54580100, 'ssdt', [0xf, 0, 0, 1], 156),
                                       (0x54580102, 'ssdt', [0, 0, 0xf, 1], 156),
                                       (0x54580102, 'none', [0, 0, 0, 0], 0)):
            with self.subTest(mark=mark, kind=kind):
                *states, gpu = self.run_on(mark, kind)(*ask)
                self.assertEqual((states, len(gpu)), (want, len(before) + more))
                self.assertEqual(gpu[:len(before) - 2], before[:-2])
                if more:
                    self.assertEqual(struct.unpack_from('<Q', gpu, len(before) - 2 + 14)[0], 0x271c00000)


if __name__ == '__main__':
    unittest.main()
