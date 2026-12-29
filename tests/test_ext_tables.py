#!/usr/bin/env python3
"""The firmware's tables for the USB-C ports and display pipes (E7).

The C builder reads a recorded device tree.  Its tables must be accepted by the
checks of the drivers and equal a calculation that shares no code with it.
"""
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / 'tools'), str(ROOT / 'tools' / 'usb')]

import gen_port_acpi  # noqa: E402
import gen_usb_acpi  # noqa: E402
from tb_extdisplay.adt import find, load_adt  # noqa: E402

FIRMWARE = ROOT / 'drivers' / 'apple-extdisplay' / 'firmware'
TYPEC = ROOT / 'drivers' / 'apple-typec'
DCP = ROOT / 'drivers' / 'apple-dcp'
COMMON = ROOT / 'drivers' / 'apple-extdisplay' / 'common'
STRICT = ['-std=c11', '-g', '-O1', '-fsanitize=address,undefined', '-fno-sanitize-recover=all',
          '-Wall', '-Wextra', '-Wpedantic', '-Wshadow', '-Werror']
STRICTER = ['-Wconversion', '-Wsign-conversion']
LOW = (0x100000, 0x8a0100000, 0x3ff00000)  # J313GuestLayout.dsc.inc
MARK = 0x54580102  # dispext0, port 1


def adt_path():
    named = os.environ.get('J313_ADT_BIN')
    if named:
        return Path(named)
    for parent in ROOT.parents:
        path = parent / '.worktrees/ans-native/.local/ans-native/ANSDART001-R3/adt.bin'
        if path.is_file():
            return path
    return None


ADT = adt_path()


class Builder:
    """The compiled test program."""

    def __init__(self, directory):
        self.directory = Path(directory)
        self.program = self.directory / 'ext_tables'
        includes = [FIRMWARE, TYPEC / 'hw', DCP / 'hw', DCP / 'core' / 'include',
                    COMMON / 'include', TYPEC / 'phy']
        sources = [ROOT / 'tests/ext_tables_test.c', FIRMWARE / 'ext_tables.c',
                   TYPEC / 'hw/atc_table.c', TYPEC / 'hw/atc_hw.c', DCP / 'hw/dcp_table.c',
                   DCP / 'hw/dcp_hw.c', DCP / 'hw/dcp_chips.c', *sorted((DCP / 'core/src').glob('*.c')),
                   *sorted((COMMON / 'src').glob('*.c')), TYPEC / 'phy/atcphy.c']
        objects = []
        for n, source in enumerate(sources):
            objects.append(str(self.directory / f'{n}.o'))
            flags = STRICT + (STRICTER if source.name != 'atcphy.c' else
                              ['-Wno-gnu-zero-variadic-macro-arguments'])
            subprocess.run(['cc', *flags, *(f'-I{i}' for i in includes), '-c', str(source),
                            '-o', objects[-1]], check=True)
        subprocess.run(['cc', '-fsanitize=address,undefined', '-o', str(self.program), *objects],
                       check=True)

    def run(self, tree, mark=MARK, low=LOW, name='out', once=()):
        base = self.directory / name
        for suffix in ('.appt', '.apdp', '.ssdt'):
            (self.directory / (name + suffix)).unlink(missing_ok=True)
        path = self.directory / 'tree'
        path.write_bytes(tree)
        r = subprocess.run([str(self.program), str(path), hex(mark), *map(hex, low), str(base), *once],
                           capture_output=True, text=True)
        out = {}
        for suffix in ('appt', 'apdp', 'ssdt'):
            file = self.directory / f'{name}.{suffix}'
            out[suffix] = file.read_bytes() if file.is_file() else None
        return r, out


def u32(blob, at):
    return struct.unpack_from('<I', blob, at)[0]


def reg(root, path, index):
    """Address and size as the CPU sees them."""
    base, size = struct.unpack_from('<QQ', find(root, path).props['reg'], index * 16)
    ranges = find(root, '/arm-io').props['ranges']
    for child, parent, length in struct.iter_unpack('<QQQ', ranges):
        if child <= base < child + length:
            return base - child + parent, size
    raise AssertionError(path)


def port_blocks(root):
    core = reg(root, '/arm-io/atc-phy1', 3)[0]
    return {
        'I2c': reg(root, '/arm-io/i2c0', 0), 'Usb': reg(root, '/arm-io/usb-drd1', 0),
        'Crossbar': reg(root, '/arm-io/atc1-dpxbar', 0), 'Pins': reg(root, '/arm-io/gpio', 0),
        'Pipe': reg(root, '/arm-io/usb-drd1', 3), 'PhyCore': (core, 0x4c000),
        'PhyAxi': (reg(root, '/arm-io/atc-phy1', 24)[0], 0x4000),
        'PhyUsb2': reg(root, '/arm-io/atc-phy1', 0),
        'PhyDp': (reg(root, '/arm-io/atc-phy1', 20)[0], 0x8000),
        'Dart0': reg(root, '/arm-io/dart-usb1', 0), 'Dart1': reg(root, '/arm-io/dart-usb1', 1)}


# m1n1 src/atc_tunables.c: property suffix, slot of ATC_TABLE_TUNABLES, offset of the group.
GROUPS = [('ATC0AXI2AF', 0, 0), ('ATC_FABRIC', 1, 0x45000), ('USB_ACIOPHY_TOP', 1, 0),
          ('AUS_CMN_SHM', 1, 0xa00), ('AUS_CMN_TOP', 1, 0x800), ('AUSPLL_CORE', 1, 0x2200),
          ('AUSPLL_TOP', 1, 0x2000), ('CIO3PLL_CORE', 1, 0x2a00), ('CIO3PLL_TOP', 1, 0x2800),
          ('CIO_CIO3PLL_TOP', 1, 0x2800)]
for _kind, _slot in (('USB', 3), ('DP', 5), ('CIO', 7)):
    for _lane, _base in ((0, 0x9000), (1, 0x10000)):
        for _part, _at in (('TX_TOP', 0x3000), ('RX_TOP', 0), ('RX_SHM', 0x2000), ('RX_EQ', 0x1000)):
            if _kind != 'DP' or _part == 'TX_TOP':
                GROUPS.append((f'{_kind}_LN{_lane}_AUSPMA_{_part}', _slot + _lane, _base + _at))
# m1n1 src/kboot_atc.c: fuse word, bit, length, register, mask.
FUSES = [[(0x434, 9, 6, 0x2a38, 0x7f), (0x434, 15, 6, 0x2a38, 0xfe0000),
          (0x434, 21, 2, 0x2aa4, 0x60000), (0x434, 23, 3, 0x2a20, 0x1c000),
          (0x434, 4, 5, 0xa04, 0x7c), (0x430, 29, 2, 0x222c, 0x600),
          (0x430, 26, 3, 0x222c, 0x7000), (0x434, 2, 2, 0x22a4, 0x60000),
          (0x430, 31, 3, 0x2220, 0x1c000), (0x434, 4, 5, 0xa04, 0x7c)],
         [(0x438, 19, 6, 0x2a38, 0x7f), (0x438, 25, 6, 0x2a38, 0xfe0000),
          (0x438, 31, 1, 0x2aa4, 0x60000), (0x438, 14, 5, 0xa04, 0x7c),
          (0x43c, 0, 1, 0x2aa4, 0x60000), (0x43c, 1, 3, 0x2a20, 0x1c000),
          (0x438, 7, 2, 0x222c, 0x600), (0x438, 4, 3, 0x222c, 0x7000),
          (0x438, 12, 2, 0x22a4, 0x60000), (0x438, 9, 3, 0x2220, 0x1c000),
          (0x438, 14, 4, 0xa04, 0x7c)]]


def fuse_word(address):
    """Read32 of the test program."""
    mixed = address * 0x9e3779b1 & 0xffffffff
    return mixed ^ mixed >> 16


def expected_tuning(root, port=1):
    slots = [[] for _ in range(9)]
    phy = find(root, f'/arm-io/atc-phy{port}')
    for name, slot, offset in GROUPS:
        for word, mask, value in struct.iter_unpack('<III', phy.props['tunable_' + name]):
            slots[slot].append((offset + (word & 0xffffff), mask, value))
    for word, bit, length, register, mask in FUSES[port]:
        at = 0x23d2bc000 + word
        value = (fuse_word(at) | fuse_word(at + 4) << 32) >> bit & ((1 << length) - 1)
        slots[1].append((register, mask, value * (mask & -mask)))
    return slots


def pack(node):
    out = struct.pack('<II', len(node.props), len(node.children))
    for name, value in node.props.items():
        out += name.encode().ljust(32, b'\0') + struct.pack('<I', len(value)) + value
        out += bytes(-len(value) % 4)
    return out + b''.join(map(pack, node.children))


@unittest.skipUnless(ADT, 'the recorded device tree is not here')
class ExtTables(unittest.TestCase):
    maxDiff = None

    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(cls.temp.cleanup)
        cls.builder = Builder(cls.temp.name)
        cls.tree = ADT.read_bytes()
        cls.root = load_adt(cls.tree)
        cls.result, cls.out = cls.builder.run(cls.tree)

    def test_drivers_accept_and_damage_is_harmless(self):
        self.assertEqual(self.result.returncode, 0, self.result.stderr[-2000:])
        self.assertTrue(self.result.stdout.endswith('OK\n'), self.result.stdout)
        # 11 trims, all within one 32-bit word
        self.assertIn('READS 11\n', self.result.stdout)

    def test_words_of_the_firmware_headers(self):
        """EDK2 includes MdePkg Base.h before every file, and it defines these words."""
        words = ('IN=', 'OUT=', 'OPTIONAL=', 'CONST=const', 'STATIC=static', 'VOID=void', 'TRUE=1',
                 'FALSE=0', 'MAX(a,b)=0', 'MIN(a,b)=0', 'ABS(a)=0', 'EFIAPI=')
        for name in ('ext_tables.c', 'ext_publish.c'):
            r = subprocess.run(['cc', '-fsyntax-only', '-Wall', '-Wextra', '-Werror', *(f'-D{w}' for w in words),
                                str(FIRMWARE / name)], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[:600])

    def test_port_table(self):
        t = self.out['appt']
        self.assertEqual(struct.unpack_from('<HHIIIII', t, 36), (1, 64, 1, 464, 1, 24, u32(t, 56)))
        self.assertEqual(struct.unpack_from('<12I', t, 64),
                         (1, 2, 0x3f, 106, 212, 0, 0, 1, 0xffffffff, 0, 0xffffffff, 0xffffffff))
        names = [t[112 + 24 * n:136 + 24 * n].rstrip(b'\0').decode() for n in range(7)]
        self.assertEqual(names, ['usbc,cd3217', 'i2c,t8101', 'gpio,t8101', 'atc-phy,t8103',
                                 'usb-drd,t8103', 'atc-dpxbar,t8103', 'dart,t8020'])
        blocks = port_blocks(self.root)
        self.assertEqual([struct.unpack_from('<QQ', t, 280 + 16 * n) for n in range(11)],
                         [blocks[name] for name in gen_port_acpi.BLOCKS])
        self.assertEqual(struct.unpack_from('<QQQ', t, 528), LOW)
        first = self.check_tuning(t, 64, 552, 0, 1)
        self.assertEqual((u32(t, 56), len(t)), (first, 552 + 12 * first))

    def check_tuning(self, t, row, rows, first, port):
        for n, want in enumerate(expected_tuning(self.root, port)):
            at, count = struct.unpack_from('<II', t, row + 392 + 8 * n)
            self.assertEqual((at, count), (first, len(want)), n)
            self.assertEqual([struct.unpack_from('<III', t, rows + 12 * (at + i))
                              for i in range(count)], want, n)
            first += count
        return first

    def test_known_addresses(self):
        """The values of J313 that the design names, not read from the tree here."""
        t = self.out['appt']
        base = [struct.unpack_from('<Q', t, 280 + 16 * n)[0] for n in range(11)]
        self.assertEqual(base, [0x235010000, 0x502280000, 0x50304c000, 0x23c100000, 0x502a84000,
                                0x503000000, 0x500000000, 0x502a90000, 0x503050000, 0x502f00000,
                                0x502f80000])

    def test_pipe_table(self):
        t = self.out['apdp']
        row = 64
        self.assertEqual(len(t), 64 + 528 + 24)
        self.assertEqual(struct.unpack_from('<4I', t, row), (1, 2, 2, 7))
        self.assertEqual(t[row + 16:row + 40].rstrip(b'\0'), b'dcpext,t8103')
        self.assertEqual(struct.unpack_from('<7Q', t, row + 40),
                         (0xf00000000, 0x9ffeb4000, 0x9ffedc000, 0x10000000, 0x20000000,
                          0x4000, 0xfc000000))

    def test_pipe_table_rows(self):
        t = self.out['apdp']
        row = 64
        blocks = [struct.unpack_from('<QQ', t, row + 96 + 16 * n) for n in range(3)]
        self.assertEqual(blocks, [(0x271c00000, 0x6c000), (0x27130c000, 0x4000),
                                  (0x271304000, 0x4000)])
        self.assertEqual([struct.unpack_from('<4Q', t, row + 144 + 32 * n) for n in range(3)],
                         [(0, 0x9e2338000, 0x300000, 0), (0x300000, 0x9e1338000, 0x1000000, 0),
                          (0, 0, 0, 0)])
        self.assertEqual([struct.unpack_from('<QQ', t, row + 400 + 16 * n) for n in range(8)],
                         [reg(self.root, '/arm-io/dispext0', n) for n in range(7)] + [(0, 0)])
        self.assertEqual(struct.unpack_from('<QQQ', t, row + 528), LOW)

    def test_marks(self):
        for mark in (0, 0xffffffff, 0x54570102, 0x54580000):
            r, out = self.builder.run(self.tree, mark, name='none')
            self.assertEqual(r.returncode, 0, r.stderr[-500:])
            self.assertEqual(set(out.values()), {None}, hex(mark))
        r, out = self.builder.run(self.tree, 0x54580100, name='pipe')
        self.assertEqual((out['appt'], out['apdp']), (None, self.out['apdp']), r.stderr[-500:])
        r, out = self.builder.run(self.tree, 0x54580002, name='port')
        self.assertIsNone(out['apdp'])
        self.assertEqual(struct.unpack_from('<4I', out['appt'], 96), (0xffffffff,) * 4)
        r, out = self.builder.run(self.tree, 0x54580103, name='both')
        self.assertEqual((u32(out['appt'], 40), u32(out['appt'], 64), u32(out['appt'], 528)), (2, 0, 1))
        first = self.check_tuning(out['appt'], 64, 1016, 0, 0)
        self.assertEqual(self.check_tuning(out['appt'], 528, 1016, first, 1), u32(out['appt'], 56))
        r, out = self.builder.run(self.tree, 0x54580104, name='missing')  # no third port
        self.assertEqual((out['appt'], out['ssdt']), (None, None))

    def changed(self, path, name, change, once='once'):
        """What the builder makes of a tree with one other property."""
        root = load_adt(self.tree)
        props = find(root, path).props
        value = change(props[name])
        if value is None:
            del props[name]
        else:
            props[name] = value
        r, out = self.builder.run(pack(root), name='changed', once=(once,))
        self.assertEqual(r.returncode, 0, r.stderr[-800:])
        return out

    def test_unexpected_trees(self):
        """Refused by the firmware; each table for itself, the caller installs what belongs together."""
        both = ('appt', 'apdp', 'ssdt')
        self.assertEqual(self.changed('/arm-io/dcpext', 'audio', lambda v: v), self.out)

        def at(offset, data):
            return lambda v: v[:offset] + data + v[offset + len(data):]

        def cpu(change):  # the entry of DISPEXT_CPU0
            def apply(v):
                n = next(i for i in range(0, len(v), 0x30) if v[i + 32:i + 0x30].rstrip(b'\0') == b'DISPEXT_CPU0')
                return change(v, n)
            return apply

        phy, firmware = '/arm-io/atc-phy1', '/arm-io/dcpext/iop-dcpext-nub'
        segment = struct.Struct('<4Q')
        cases = [
            (('appt',), '/arm-io/gpio', '#gpio-pins', lambda v: v[:2]),
            (('appt', 'ssdt'), '/arm-io/usb-drd1', 'reg', lambda v: v[:48]),
            (('appt',), phy, 'tunable_AUS_CMN_TOP', lambda v: None),
            (('appt',), phy, 'tunable_AUS_CMN_TOP', lambda v: v + struct.pack('<I', 0x20000000)),
            (('appt',), phy, 'tunable_AUS_CMN_TOP', at(3, b'\x10')),      # a 16-bit access
            (('appt',), phy, 'tunable_AUS_CMN_TOP', at(0, b'\x00\x40')),  # behind the group
            (('appt',), '/arm-io/gpio', 'compatible', lambda v: b'g' * 24 + b'\0'),
            (('appt',), '/arm-io/gpio', 'compatible', lambda v: b'\0'),
            (('apdp',), '/arm-io/dart-dcpext', 'pt-region-0', lambda v: v + bytes(8)),
            (('apdp',), '/arm-io/dispext0', 'reg', lambda v: (v + v)[:9 * 16]),
            (('apdp',), firmware, 'asc-dram-mask', lambda v: v + bytes(4)),
            (('apdp',), firmware, 'segment-ranges', lambda v: v + bytes(4)),
            (('apdp',), firmware, 'segment-ranges', at(16, bytes(8))),
            (('apdp',), firmware, 'segment-ranges', lambda v: v + b''.join(
                segment.pack(0x9d0000000 + n * 0x4000, 0, 0xf70000000 + n * 0x4000, 0x4000) for n in range(7))),
            (('ssdt',), '/arm-io/pmgr', 'devices', cpu(lambda v, n: v[:n + 0x2f])),
            (('ssdt',), '/arm-io/pmgr', 'devices', cpu(lambda v, n: v[:n] + bytes([v[n] | 0x10]) + v[n + 1:])),
            (('ssdt',), '/arm-io/pmgr', 'ps-regs', at(5 * 12 + 4, b'\xf0\xff\xff\x0f')),
            (both, '/arm-io', 'ranges', lambda v: v[:23]),
            (both, '/', '#address-cells', lambda v: v[:2]),
        ]
        for refused, path, name, change in cases:
            with self.subTest(path=path, name=name, n=refused):
                out = self.changed(path, name, change)
                self.assertEqual([k for k in both if out[k] is None], list(refused))

    def test_crossbar_input(self):
        """The tree says at which input of the crossbar a pipe is, and on which switch."""
        row = 64 + 9 * 4  # the first pipe; before it the panel, which has none
        self.assertEqual(u32(self.out['appt'], row), 0)
        for endpoint, port, want in ((0, 1, 1), (1, 0, 2), (1, 1, 3)):
            root = load_adt(self.tree)
            props = find(root, '/arm-io/dcpext').props
            props['dp-switch-ufp-endpoint'] = struct.pack('<I', endpoint)
            props['dp-switch-ufp-port'] = struct.pack('<I', port)
            # The driver knows two inputs of this chip and refuses a third.
            r, out = self.builder.run(pack(root), name='input',
                                      once=('refused' if want > 1 else 'once',))
            self.assertEqual(r.returncode, 0, r.stderr[-800:])
            self.assertEqual(None if want > 1 else want, out['appt'] and u32(out['appt'], row))
        for name, change in (('dp-switch-ufp-endpoint', lambda v: None),
                             ('dp-switch-ufp-endpoint', lambda v: struct.pack('<I', 8)),
                             ('dp-switch-ufp-port', lambda v: v[:2]),
                             ('dp-switch-ufp-port', lambda v: struct.pack('<I', 2)),
                             ('dp-switch-parent', lambda v: None),
                             ('dp-switch-parent', lambda v: struct.pack('<I', 0x5a))):
            with self.subTest(name=name):
                out = self.changed('/arm-io/dcpext', name, change)
                self.assertIsNone(out['appt'])
                self.assertEqual(out['apdp'], self.out['apdp'])

    def test_overlapping_blocks(self):
        """A block inside the window of xHCI: no names, and the driver refuses the table."""
        usb = find(self.root, '/arm-io/usb-drd1').props['reg'][:16]
        out = self.changed('/arm-io/atc-phy1', 'reg', lambda v: usb + v[16:], 'refused')
        self.assertEqual((out['appt'], out['ssdt'], out['apdp']), (None, None, self.out['apdp']))

    def test_expected_variants(self):
        """What may be missing."""
        out = self.changed('/arm-io/atc-phy1', 'tunable_CIO_CIO3PLL_TOP', lambda v: None)
        self.assertEqual(out, self.out)

    def test_only_devices_of_the_chip(self):
        """A node of the same name behind /arm-io is not one of its devices."""
        root = load_adt(self.tree)
        io = find(root, '/arm-io')
        node = io.child('dispext0')
        io.children.remove(node)
        root.children.insert(root.children.index(io) + 1, node)
        r, out = self.builder.run(pack(root), 0x54580100, name='moved', once=('once',))
        self.assertEqual((r.returncode, out['apdp'], out['ssdt']), (0, None, None), r.stderr[-800:])

    def test_port_without_a_row(self):
        tree = self.tree
        for old, new in ((b'atc-phy1\0', b'atc-phy2\0'), (b'usb-drd1\0', b'usb-drd2\0'),
                         (b'dart-usb1\0', b'dart-usb2\0'), (b'atc1-dpxbar\0', b'atc2-dpxbar\0')):
            self.assertIn(old, tree)
            tree = tree.replace(old, new)
        root = load_adt(tree)
        find(root, '/arm-io/atc-phy2').props['instance'] = struct.pack('<I', 2)
        r, out = self.builder.run(pack(root), 0x54580104, name='third', once=('once',))
        self.assertEqual((r.returncode, out['appt'], out['ssdt']), (0, None, None), r.stderr[-800:])

    def test_other_chip_is_refused(self):
        for old, new in ((b'atc-phy,t8103\0', b'atc-phy,t8112\0'), (b'dispext0,t8103\0', b'dispext0,t8112\0')):
            r, out = self.builder.run(self.tree.replace(old, new), name='chip')
            self.assertEqual(r.returncode, 0, r.stderr[-500:])
            self.assertIsNone(out['ssdt'])

    @unittest.skipUnless(shutil.which('iasl'), 'iasl unavailable')
    def test_names_against_iasl(self):
        """The SSDT, disassembled, and its buffers against what iasl makes of the same resources."""
        blocks = port_blocks(self.root)
        window, rest = gen_port_acpi.areas(blocks)
        port = (gen_usb_acpi.qword_memory(*window) + gen_usb_acpi.interrupt(857) +
                gen_port_acpi.shared_interrupt(190) +
                ''.join(gen_usb_acpi.qword_memory(*a) for a in rest))
        pipe = (gen_usb_acpi.qword_memory(0x271c00000, 0x6c000) + gen_usb_acpi.interrupt(469) +
                gen_usb_acpi.interrupt(481) + gen_usb_acpi.qword_memory(0x27130c000, 0x4000) +
                gen_usb_acpi.qword_memory(0x271304000, 0x4000))
        source = ('DefinitionBlock ("", "SSDT", 2, "Apple ", "EXTNAMES", 1)\n{\n Scope (\\_SB)\n {\n'
                  f'  Name (XUR1, ResourceTemplate ()\n  {{\n{port}  }})\n'
                  f'  Name (XPRS, ResourceTemplate ()\n  {{\n{pipe}  }})\n'
                  '  Name (XPWR, Package () { 0x23B700378 })\n }\n}\n')
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'want.asl').write_text(source)
            subprocess.run(['iasl', '-oa', 'want.asl'], cwd=d, check=True, capture_output=True)
            (Path(d) / 'have.aml').write_bytes(self.out['ssdt'])
            text = {}
            for name in ('want', 'have'):
                subprocess.run(['iasl', '-d', name + '.aml'], cwd=d, check=True, capture_output=True)
                body = (Path(d) / (name + '.dsl')).read_text()
                # iasl may write the same length in fewer bytes
                text[name] = re.sub(r'Buffer \(0x0*', 'Buffer (0x', body[body.index('Scope (\\_SB'):])
        self.assertEqual(text['have'], text['want'])


if __name__ == '__main__':
    unittest.main()
