"""The remembered slab of the demand pool against the allocator without it.

EXP3253 inferred cost: 2,022 tiler leases each walked about 1,390 slabs twice.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
SOURCE = RENDER / 'src/render_pool_slab.c'

DROP = '''  if (Slabs->Packed != 0 && Slab->Live >= Slabs->Packed->Live)
    Slabs->Packed = 0;
'''
# name, text, replacement, occurrences, seen by comparing the two allocators
# alone (else only by the invariants of the new fields)
FAULTS = [
    ('release never ends the choice', DROP, '', 1, True),
    ('release keeps an equal', 'Slab->Live >= Slabs->Packed->Live',
     'Slab->Live > Slabs->Packed->Live', 1, True),
    ('release not subtracted', '  --Slabs->LiveSlots;\n', '', 1, True),
    ('take not added', '      ++Slabs->LiveSlots;\n', '', 1, True),
    ('lease not added', '  ++slot_slab->Live;\n  ++Slabs->LiveSlots;\n',
     '  ++slot_slab->Live;\n', 1, True),
    ('full slab kept', 'Slab->FreeMask != 0u ? Slab : 0', 'Slab', 1, False),
    ('drain keeps the choice', '  Slabs->Packed = 0;\n  Slabs->LiveSlots = 0u;\n',
     '  Slabs->LiveSlots = 0u;\n', 1, False),
    ('any slab is the choice', 'Slabs->Packed = Slab->FreeMask != 0u ? Slab : 0',
     'Slabs->Packed = Slabs->List->FreeMask != 0u ? Slabs->List : 0', 1, True),
]


class PoolSlabPacked(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.folder = tempfile.TemporaryDirectory()
        cls.tmp = Path(cls.folder.name)
        cls.fixed = [cls.compile(RENDER / 'tests' / name) for name in
                     ('render_pool_slab_equal_test.c', 'render_pool_slab_old.c')]

    @classmethod
    def tearDownClass(cls):
        cls.folder.cleanup()

    @classmethod
    def compile(cls, source):
        out = cls.tmp / (source.stem + '.o')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror',
            '-Wno-unused-parameter', '-fsanitize=address,undefined',
            '-fno-sanitize-recover=all', '-I' + str(RENDER / 'include'),
            '-c', str(source), '-o', str(out)], check=True)
        return out

    def build(self, source):
        out = self.tmp / 'equal'
        subprocess.run(['clang', '-fsanitize=address,undefined',
            *map(str, self.fixed), str(self.compile(source)), '-o', str(out)], check=True)
        return str(out)

    def test_equal_to_the_allocator_without_it(self):
        run = subprocess.run([self.build(SOURCE)], capture_output=True, text=True,
                             timeout=30)
        self.assertEqual(run.returncode, 0, run.stderr)

    def test_planted_faults_are_seen(self):
        text = SOURCE.read_text()
        for name, old, new, count, compared in FAULTS:
            with self.subTest(name):
                self.assertEqual(text.count(old), count)
                bad = self.tmp / 'bad.c'
                bad.write_text(text.replace(old, new))
                args = [self.build(bad), '60'] + (['compare-only'] if compared else [])
                run = subprocess.run(args, capture_output=True, text=True, timeout=30)
                self.assertNotEqual(run.returncode, 0)
                if compared:
                    self.assertEqual(run.returncode, 3, run.stderr[-600:])


if __name__ == '__main__':
    unittest.main()
