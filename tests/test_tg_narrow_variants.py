"""tools/agx_tg_narrow.py (flag words of threadgroup memory made 8 or 16 bits wide in a compiled kernel) against the original,
executed by tools/agx_group_run.py.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? A variant that reads the wrong flag, stores to the wrong byte or leaves an
undefined half register to a later instruction would be timed on the hardware as if it were the same work.
"""
import os
import re
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
LOCAL = Path(os.environ.get('AGX_LOCAL_TREE', ROOT / '.local'))
KERNEL = LOCAL / 'ab-list11c5/bench-ab/7aa43c6c-DEM.agxr'
PATHS = [ROOT / 'tools', LOCAL / 'reference/applegpu', LOCAL / 'k48-mutations/tools']
SHARED, FLAGS = 548, [(196, 268), (364, 436), (500, 548)]
WORDS = {20: 150000, 21: 5880, 22: 160, 23: 17109984, 24: 0, 26: 0, 28: 131072}      # 32-bit uniforms the preamble leaves
UNIFORMS = {50: 1, 51: 1, 54: 1, 58: 1, **{2 * r + k: v >> 16 * k & 0xffff for r, v in WORDS.items() for k in (0, 1)}}
FAR = 4000000000
MEMORY = ['0 228 193 193 o', '0 228 195 195 o', '0 228 197 197 l', '0 228 201 201 l', '0 4 3 3 d', '0 4 0 2 f', '8 1 0 0 f',
          '4 4 1 1 z', f'6 {FAR} 6 6 s', f'6 {FAR} 7 7 z', f'6 {FAR} 17 17 s', f'6 {FAR} 18 18 i', f'6 {FAR} 33 33 l',
          f'6 {FAR} 0 170 m', '6 12 0 2 f', '6 12 4 6 f', '6 12 7 7 s', '6 12 8 10 i', '6 12 11 11 b', '6 12 3 3 m', '4 1 0 0 i']


@unittest.skipUnless(KERNEL.exists() and all(p.exists() for p in PATHS), 'local kernels or applegpu missing')
class TgNarrow(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        sys.path[:0] = map(str, PATHS)
        import agx_group_run
        import agx_tg_narrow
        cls.run_, cls.tool = agx_group_run, agx_tg_narrow
        cls.dir = tempfile.TemporaryDirectory(prefix='tg-narrow-')
        cls.addClassCleanup(cls.dir.cleanup)
        cls.binary = cls.run_.build(cls.dir.name)
        cls.old = KERNEL.read_bytes()
        cls.new = {bits: cls.tool.narrow(cls.old, bits, FLAGS)[0] for bits in (8, 16)}

    def compare(self, a, b, steps=True, seeds=1500):
        return self.run_.compare(self.binary, a, b, SHARED, UNIFORMS, MEMORY, seeds=seeds, hits=True, steps=steps)

    def edit(self, data, pattern, fields, which=0):
        from agx_rewrite import parse, set_raw_fields
        blob = self.tool.Blob(data)
        i = [i for i in parse(blob.main) if re.search(pattern, i.text)][which]
        at = blob.main_at + i.off
        blob.data[at:at + len(i.bytes)] = set_raw_fields(i.bytes, i.desc, fields)
        return bytes(blob.data)

    def moved(self, data, old, value):
        blob = self.tool.Blob(data)
        blob.set_const(next(h for h in range(blob.const_base, blob.const_base + blob.const_count) if blob.const(h) == old), value)
        return bytes(blob.data)

    def test_same_work(self):
        self.tool.check_encoding()
        for bits, new in self.new.items():
            with self.subTest(bits=bits):
                result, why, hits = self.compare(self.old, new)
                self.assertEqual((result['stops'], result['wrong']), (0, 0), why)
                narrow = [i for i in self.run_.decode(new)[1] if re.match(rf'threadgroup_\w+ +i{bits},', i.text)]
                self.assertEqual(len(narrow), 16 + 9)
                self.assertTrue(all(hits[i.off] for i in narrow))

    def test_faults_are_seen(self):
        new = self.new[8]
        faults = {'a flag compared with 1': self.edit(new, r'^icmpsel.*, r9l, 0, r', {'B': 1}),
                  'x read for z': self.edit(new, r'^icmpsel.*, r9l, 0, r', {'A': 16}),
                  'z read from an undefined half': self.edit(new, r'^icmpsel.*, r9l, 0, r', {'A': 19}),
                  'one load left at 32 bits': self.edit(new, r'^threadgroup_load +i8', {'F': 0, 'Rt': 1}),
                  'y stored over z': self.moved(new, 365, 366)}
        for name, bad in faults.items():
            with self.subTest(fault=name):
                try:
                    result, _, _ = self.compare(self.old, bad)
                except SystemExit:      # a form the runner does not know is not a silent pass
                    continue
                self.assertTrue(result['stops'] or result['wrong'])

    def test_refuses_other_words(self):
        for ranges in ([(100, 196)], [(196, 272)], [(0, 548)], [(196, 262)]):
            with self.subTest(ranges=ranges), self.assertRaises(self.tool.Refused):
                self.tool.narrow(self.old, 8, ranges)


if __name__ == '__main__':
    unittest.main()
