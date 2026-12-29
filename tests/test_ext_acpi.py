#!/usr/bin/env python3
"""ACPI of the USB-C ports and display pipes that Windows owns (E7).

The fragments of the DSDT, compiled by iasl and run by acpiexec together with the SSDT that
the firmware builds; the reset method against a model of the power word.
"""
import fcntl
import re
import shutil
import struct
import subprocess
import tempfile
import unittest
from pathlib import Path

import tests.test_ext_tables as tables
from tb_extdisplay.adt import find, load_adt

FIRMWARE = tables.FIRMWARE
SELF = 'QWordMemory (ResourceConsumer, PosDecode, MinFixed, MaxFixed, NonCacheable, ReadWrite, ' \
       '0, 0x204000000, 0x207FFFFFF, 0, 0x4000000)'


def iasl(directory, name, source):
    path = Path(directory) / (name + '.asl')
    path.write_text(source)
    # 3144: a method's local name; the compiler's own remarks are no findings
    r = subprocess.run(['iasl', '-we', '-p', name, path.name], cwd=directory, capture_output=True, text=True)
    if r.returncode != 0:
        raise AssertionError(r.stdout + r.stderr)
    return Path(directory) / (name + '.aml')


def dsdt(pipes, extra=''):
    """A small DSDT around the two fragments."""
    return ('DefinitionBlock ("", "DSDT", 2, "Apple ", "HOST    ", 1)\n{\nScope (\\_SB)\n{\n'
            + (FIRMWARE / 'ExtPorts.asl.inc').read_text() +
            'Device (AGX0)\n{\nName (_HID, "APPL0002")\n'
            f'Name (OWNR, ResourceTemplate () {{ {SELF} }})\n' + pipes +
            'Method (_CRS, 0, Serialized) { Return (XADD (OWNR)) }\n}\n' + extra + '}\n}\n')


MARK_AT = 0x235200F10
HYPERVISOR = f'''DefinitionBlock ("", "SSDT", 2, "TEST  ", "MARK    ", 1)
{{
OperationRegion (UART, SystemMemory, 0x{MARK_AT:X}, 0x04)
Field (UART, DWordAcc, NoLock, Preserve) {{ WORD, 32 }}
Method (SETM, 1, Serialized)
{{
    WORD = Arg0
    Return (WORD)
}}
}}
'''


class Machine:
    """acpiexec with the tables; one value per evaluated object.  mark: what the hypervisor
    says at MARK_AT."""

    def __init__(self, directory, amls, fill=0, mark=None):
        self.directory, self.amls, self.fill = directory, [str(a) for a in amls], fill
        self.mark = mark
        if mark is not None:
            self.amls.append(str(iasl(directory, 'mark', HYPERVISOR)))

    def __call__(self, *commands):
        if self.mark is not None:
            said, *values = self.evaluate(f'\\SETM {self.mark:#x}', *commands)
            if said != self.mark:
                raise AssertionError(self.log[-3000:])
            return values
        return self.evaluate(*commands)

    def evaluate(self, *commands):
        # Memory keeps its content only within one run
        # On macOS its semaphores have the same names in every process: one at a time
        with open(Path(tempfile.gettempdir()) / 'acpiexec-one-at-a-time', 'w') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            r = subprocess.run(['acpiexec', '-fv', hex(self.fill), '-b',
                                ';'.join('evaluate ' + c for c in commands), *self.amls],
                               cwd=self.directory, capture_output=True, text=True)
        out = r.stdout + r.stderr
        self.log = out
        # its own bookkeeping of memory is no finding
        if re.search(r'AE_(?!OK)|ACPI Error: (?!\d+ \(0x\w+\) Outstanding)|ACPI Warning', out):
            raise AssertionError(out[-3000:])
        parts = re.split(r'Evaluating \\', out)[1:]
        if len(parts) != len(commands):
            raise AssertionError(out[-3000:])
        return [self.value(p) for p in parts]

    @staticmethod
    def value(text):
        m = re.search(r'\[Integer\] = ([0-9A-F]+)', text)
        if m:
            return int(m[1], 16)
        rows = re.findall(r' [0-9A-F]{4}: ((?:[0-9A-F]{2} )+)', text)
        return bytes.fromhex(''.join(rows))


@unittest.skipUnless(tables.ADT, 'the recorded device tree is not here')
class Publish(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.program = Path(cls.temp.name) / 'publish'
        subprocess.run(['cc', *tables.STRICT, *tables.STRICTER, f'-I{FIRMWARE}',
                        str(tables.ROOT / 'tests/ext_publish_test.c'), str(FIRMWARE / 'ext_publish.c'),
                        str(FIRMWARE / 'ext_tables.c'), '-o', str(cls.program)], check=True)

    def run_with(self, mark, fail=0, tree=None):
        path = Path(self.temp.name) / 'tree'
        path.write_bytes(tables.ADT.read_bytes() if tree is None else tree)
        r = subprocess.run([str(self.program), str(path), hex(mark), hex(fail)],
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr[-800:])
        return r.stdout.splitlines()

    def test_all(self):
        self.assertEqual(self.run_with(0x54580102),
                         ['install APPT 1', 'install APDP 2', 'install SSDT 3', 'result 1 0'])

    def test_one_kind(self):
        self.assertEqual(self.run_with(0x54580100), ['install APDP 1', 'install SSDT 2', 'result 1 0'])
        self.assertEqual(self.run_with(0x54580002), ['install APPT 1', 'install SSDT 2', 'result 1 0'])

    def test_nothing(self):
        for mark in (0, 0xffffffff, 0x54580000):
            self.assertEqual(self.run_with(mark), ['result 0 0'])

    def test_refused_by_acpi(self):
        def again(n):  # the port without the pipe
            return [f'install APPT {n}', f'install SSDT {n + 1}', 'result 2 0']
        self.assertEqual(self.run_with(0x54580102, 1), ['install APPT refused', *again(2)])
        self.assertEqual(self.run_with(0x54580102, 2),
                         ['install APPT 1', 'install APDP refused', 'remove 1', *again(3)])
        self.assertEqual(self.run_with(0x54580102, 4),
                         ['install APPT 1', 'install APDP 2', 'install SSDT refused', 'remove 2',
                          'remove 1', *again(4)])
        self.assertEqual(self.run_with(0x54580102, 3),
                         ['install APPT refused', 'install APPT refused', 'result 3 0'])
        for mark in (0x54580100, 0x54580002):  # nothing smaller is left
            first = 'APDP' if mark & 0x100 else 'APPT'
            self.assertEqual(self.run_with(mark, 1), [f'install {first} refused', 'result 3 0'])

    def test_unexpected_tree(self):
        """A pipe that is not as expected does not take the port with it: that one carries the
        wired network."""
        root = load_adt(tables.ADT.read_bytes())
        find(root, '/arm-io/dispext0').props['compatible'] = b'dispext0,t8112\0'
        self.assertEqual(self.run_with(0x54580102, tree=tables.pack(root)),
                         ['install APPT 1', 'install SSDT 2', 'result 2 3'])
        root = load_adt(tables.ADT.read_bytes())
        find(root, '/arm-io/dcpext/iop-dcpext-nub').props['segment-ranges'] += bytes(4)
        self.assertEqual(self.run_with(0x54580102, tree=tables.pack(root)),
                         ['install APPT 1', 'remove 1', 'install APPT 2', 'install SSDT 3', 'result 2 2'])
        root = load_adt(tables.ADT.read_bytes())
        find(root, '/arm-io/atc-phy1').props['compatible'] = b'atc-phy,t8112\0'
        self.assertEqual(self.run_with(0x54580102, tree=tables.pack(root)),
                         ['result 3 3'])
        self.assertEqual(self.run_with(0x54580102, tree=b'\0' * 64), ['result 3 2'])


@unittest.skipUnless(tables.ADT and shutil.which('iasl') and shutil.which('acpiexec'),
                     'the recorded device tree or acpica is not here')
class Asl(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        d = cls.temp.name
        builder = tables.Builder(d)
        cls.dsdt = iasl(d, 'dsdt', dsdt((FIRMWARE / 'ExtPipes.asl.inc').read_text()))
        cls.names = {}
        for mark in (0x54580100, 0x54580102, 0x54580002):
            r, out = builder.run(tables.ADT.read_bytes(), mark, once=('once',))
            if r.returncode != 0:
                raise AssertionError(r.stderr[-800:])
            cls.names[mark] = Path(d) / f'names{mark:x}.aml'
            cls.names[mark].write_bytes(out['ssdt'])

    def machine(self, mark=None, names=True, fill=0):
        amls = [self.dsdt] + ([self.names[mark]] if mark and names else [])
        return Machine(self.temp.name, amls, fill, mark)

    ALL = ('\\_SB.XTPO 0', '\\_SB.XTPO 1', '\\_SB.USB0._STA', '\\_SB.USB1._STA', '\\_SB.USB1._CRS',
           '\\_SB.AGX0._CRS', '\\_SB.AGX0.DRST 1')

    def test_without_the_table(self):
        *numbers, port, gpu, reset = self.machine(fill=0xff)(*self.ALL)
        self.assertEqual((numbers, reset), ([0, 0, 0, 0], 0))
        self.assertEqual(port, b'\x79\0')
        self.assertEqual((gpu[0], len(gpu)), (0x8a, 46 + 2))

    def test_mark_alone(self):
        """No table was installed, whatever the reason: the port is still not offered to the
        driver that relies on the hypervisor's set-up."""
        *numbers, port, gpu, reset = self.machine(0x54580102, False, 0xff)(*self.ALL)
        self.assertEqual((numbers, port, len(gpu), reset), ([0, 1, 0, 0], b'\x79\0', 48, 0))

    def test_other_words_are_no_mark(self):
        for word in (0, 0xffffffff, 0x53445a05, 0x00005802):
            self.assertEqual(self.machine(word, False)('\\_SB.XTPO 0', '\\_SB.XTPO 1'), [0, 0])

    def test_port_and_pipe(self):
        *numbers, port, gpu, reset = self.machine(0x54580102, fill=0xff)(*self.ALL)
        self.assertEqual((numbers, reset), ([0, 1, 0, 0xf], 1))
        aml = self.names[0x54580102].read_bytes()
        self.assertIn(port, aml)
        self.assertEqual((port[:3], struct.unpack_from('<QQ', port, 14)[0]), (b'\x8a\x2b\0', 0x502280000))
        # behind the device's own row: the pipe's, unchanged, and one end tag
        self.assertIn(gpu[46:-2], aml)
        self.assertEqual((struct.unpack_from('<Q', gpu, 46 + 14)[0], gpu[-2]), (0x271c00000, 0x79))
        self.assertEqual(len(gpu), 46 + 3 * 46 + 2 * 9 + 2)

    def test_pipe_alone(self):
        *numbers, port, gpu, reset = self.machine(0x54580100, fill=0xff)(*self.ALL)
        self.assertEqual((numbers, port, len(gpu), reset), ([0, 0, 0, 0], b'\x79\0', 204, 1))

    def test_port_alone(self):
        *numbers, port, gpu, reset = self.machine(0x54580002, fill=0xff)(*self.ALL)
        self.assertEqual((numbers, len(gpu), reset), ([0, 1, 0, 0xf], 48, 0))

    def test_only_known_pipes_and_powered_ones(self):
        m = self.machine(0x54580100, fill=0xff)
        self.assertEqual(m('\\_SB.AGX0.DRST 0', '\\_SB.AGX0.DRST 2', '\\_SB.AGX0.DRST FFFFFFFF'), [0, 0, 0])
        self.assertEqual(self.machine(0x54580100, fill=0)('\\_SB.AGX0.DRST 1'), [0])  # not powered

    # The register replaced by a model that writes down every access.
    MODEL = '''
Name (REGV, 0x%X)
Name (LOGN, Zero)
Name (LOGV, Package (0x20) {})
Method (READ, 0, Serialized) { Return (REGV) }
Method (WRIT, 1, Serialized)
{
    LOGV [LOGN] = Arg0
    LOGN++
    REGV = %s
}
'''

    def reset(self, start, follows='Arg0'):
        text = (FIRMWARE / 'ExtPipes.asl.inc').read_text()
        text, regions = re.subn(r' *OperationRegion.*\n *Field.*\n', '', text)
        text, reads = re.subn(r'(Local\d) = PWRD\n', r'\1 = READ ()\n', text)
        text, writes = re.subn(r'PWRD = (.*)\n', r'WRIT (\1)\n', text)
        self.assertEqual((regions, reads, writes), (1, 7, 4))
        self.assertNotIn('PWRD', text)
        with tempfile.TemporaryDirectory() as d:
            aml = iasl(d, 'model', dsdt(self.MODEL % (start, follows) + text))
            shutil.copy(self.names[0x54580100], Path(d) / 'names.aml')
            machine = Machine(d, [aml, 'names.aml'])
            result, count, _ = machine('\\_SB.AGX0.DRST 1', '\\_SB.AGX0.LOGN', '\\_SB.AGX0.LOGV')
            log = machine.log[machine.log.index('Evaluating \\_SB.AGX0.LOGV'):]
            self.assertEqual(len(re.findall(r'\[Integer\] = ', log)), count)
            self.writes = [int(v, 16) for v in re.findall(r'\[Integer\] = ([0-9A-F]+)', log)]
            return result, count

    def test_reset_steps(self):
        self.assertEqual(self.reset(0x0f0003ff), (1, 4))
        self.assertEqual(self.writes, [0x0f0004ff, 0x8f0004ff, 0x0f0004ff, 0x0f0000ff])
        # bit 31 never shows: the pulse is still ended, and the answer is no
        self.assertEqual(self.reset(0x0f0003ff, '(Arg0 & 0x7FFFFFFF)'), (0, 4))
        # the reset does not end
        self.assertEqual(self.reset(0x0f0003ff, '(Arg0 | 0x80000000)'), (0, 4))
        self.assertEqual(self.reset(0x0f0003ff, '(Arg0 | 0x00000400)'), (0, 4))
        # off, or on the way: not one write
        for state in (0x0f00030f, 0x0f00034f, 0):
            self.assertEqual(self.reset(state), (0, 0))


if __name__ == '__main__':
    unittest.main()
