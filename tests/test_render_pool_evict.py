"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
A granule counted GONE while system memory does not hold its content: the next
step would give it away and lose a user's data. Every planted fault removes one
condition of that proof and must be found."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from tests import g3_vidmm_replay as replay

RENDER = Path(__file__).resolve().parents[1] / 'drivers/apple-agx/render-admission'
FAULTS = {
    'coverage': ("  if ((e->OutMask | e->Unused) != ALL_PAGES) return;\n", ""),
    'user mapping': ("  if (e->UserRefs != 0u) return;\n  if (g->Recorded", "  if (g->Recorded"),
    'later record': ("  if (g->Recorded && g->RecordSeq > e->OutSeq) return;\n", ""),
    'late page-out': ("    if (Seq <= e->OutAfter) {", "    if (0) {"),
    'page-in ends the proof': ("    ContentMayChange(Pool, i);\n    Pool->Evict[i].InBuilt",
                               "    Pool->Evict[i].InBuilt"),
    'new mapping ends the proof': ("  ContentMayChange(Pool, index);\n  e->UnmappedAt",
                                   "  e->UnmappedAt"),
    'new owner ends the proof': ("      if (Pool->Evict != 0) ContentEnds(Pool, i);", "      ;"),
    'unused tail': ("~PagesOf(i, Owner->Base, Owner->Base + Size, 0)", "(unsigned)(Size * 0u)"),
    'return at another place': ("  Owner->Left += Owner->Away;\n", ""),
    'only the first entry returns': ("  e->New = 0u;\n", ""),
    'return at the old place': ("    if (own != 0 && own->Away != 0u) --own->Away;\n    else if", "    if"),
    'entries end with the owner': ("  e->UnmappedAt = 0u;\n  e->New = 1u;\n", "  e->UnmappedAt = 0u;\n"),
    'half page-in': ("if (((e->InDone | e->Unused) & ALL_PAGES) == ALL_PAGES) {",
                     "if (e->InDone) {"),
}


def run(source, directory):
    path, exe = Path(directory) / 'pool.c', Path(directory) / 'evict'
    path.write_text(source)
    subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-O1', '-Wall', '-Wextra',
                    '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-I', str(RENDER / 'include'), str(RENDER / 'tests/render_pool_evict_test.c'),
                    str(path), '-o', str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=True, text=True)


class RenderPoolEvict(unittest.TestCase):
    source = (RENDER / 'src/render_pool_demand.c').read_text()

    def test_proof(self):
        with tempfile.TemporaryDirectory() as directory:
            result = run(self.source, directory)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_planted_faults_are_found(self):
        for name, (old, new) in FAULTS.items():
            with self.subTest(name), tempfile.TemporaryDirectory() as directory:
                self.assertEqual(self.source.count(old), 1, name)
                result = run(self.source.replace(old, new), directory)
                self.assertNotEqual(result.returncode, 0, name)
                self.assertIn('Assertion failed', result.stderr, name)


# Each place in the real page-table code where entries begin or end to count.
REFERENCES = {
    'new entries': ("""    AdmissionG3PoolUserRefs(process, candidate, first, count,
                            handle ? &handle->PoolPlacement : NULL, 1);
""", "    (void)handle;\n"),
    'replaced entries': ("  AdmissionG3PoolUserRefs(process, shadow->ResidentPtes, first, count, NULL, -1);\n", ""),
    'refused update': ("""  if (referenced)
    AdmissionG3PoolUserRefs(process, candidate, first, count, NULL, -1);
""", ""),
    'detached branch': ("""    AdmissionG3PoolUserRefs(process, shadow->ResidentPtes, 0u, 8192u, NULL, -1);
""", ""),
    'table of another level': ("    AdmissionG3PoolUserRefs(process, s->ResidentPtes, 0u, 8192u, NULL, -1);\n", ""),
    'end of process': ("      AdmissionG3PoolUserRefs(process, entry->ResidentPtes, 0u, 8192u, NULL, -1);\n", ""),
}


class UserReferences(unittest.TestCase):
    """UserRefs is the third proof. A lost decrement keeps memory for ever, a
    lost increment calls a mapped granule free."""
    generated = replay.generate()

    def replay(self, source):
        real = subprocess.run
        found = []

        def run(command, **options):
            result = real(command, **{**options, 'check': False}, capture_output=True, text=True)
            if command[0] == os.environ.get('CC', 'clang') and result.returncode:
                raise AssertionError(result.stderr[-2000:])
            found.append(result)
            return result
        with mock.patch.object(replay, 'generate', lambda *_: source), \
             mock.patch.object(replay.subprocess, 'run', run), \
             mock.patch.dict(os.environ, G3_REPLAY_R134='1'):
            replay.main()
        return found[-1]

    def test_every_way_an_entry_ends(self):
        result = self.replay(self.generated)
        self.assertEqual(result.returncode, 0, result.stderr[-2000:])
        self.assertIn('evict user refs: PASS', result.stdout)

    def test_planted_faults_are_found(self):
        for name, (old, new) in REFERENCES.items():
            with self.subTest(name):
                self.assertEqual(self.generated.count(old), 1, name)
                result = self.replay(self.generated.replace(old, new))
                self.assertNotEqual(result.returncode, 0, name)
                self.assertIn('evict_refs_agree', result.stderr, name)


if __name__ == '__main__':
    unittest.main()
