#!/usr/bin/env python3
"""Running the AGX admission generator again keeps the optional blocks of the Mu tree it writes to.

Mu trees: the versions below, read from any Mu repository beside this one (nothing is checked out)."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
import tools.generate_j313_agx_abi_admission as generator  # noqa: E402

PACKAGE = 'Platform/MacBookAirMid2020Pkg'
INCLUDE = PACKAGE + '/AcpiTables/J313AppleAgxAbiAdmission.asl.inc'
DSC = PACKAGE + '/MacBookAirMid2020.dsc'
TOOL = ROOT / 'tools/generate_j313_agx_abi_admission.py'
VERSIONS = {  # commit: the blocks its GPU device has
    '618413a5f9': (),
    'f9ebe47c': ('AGX_DISPLAY_INSTANCES',),
    '84c9331285049fa6f962f9ce13dccc6ae2a56352': ('AGX_DISPLAY_INSTANCES', 'J313_EXT_DISPLAY_ACPI'),
}


def mu_file(commit, path):
    for parent in ROOT.parents:
        for repo in (parent / 'mu', parent / '.local/mu-wt-tbx-e7'):
            if (repo / '.git').exists():
                r = subprocess.run(['git', '-C', str(repo), 'show', f'{commit}:{path}'], capture_output=True)
                if r.returncode == 0:
                    return r.stdout
    return None


class MuBlocks(unittest.TestCase):
    def run_tool(self, *arguments):
        return subprocess.run([sys.executable, str(TOOL), *arguments], capture_output=True, text=True)

    def test_a_second_run_changes_nothing(self):
        for commit, blocks in VERSIONS.items():
            include, dsc = mu_file(commit, INCLUDE), mu_file(commit, DSC)
            if include is None:
                self.skipTest('no Mu repository with ' + commit)
            with self.subTest(commit), tempfile.TemporaryDirectory() as d:
                target = Path(d, INCLUDE)
                target.parent.mkdir(parents=True)
                Path(d, DSC).write_bytes(dsc)
                target.write_bytes(include)
                self.assertEqual(tuple(b.define for b in generator.mu_blocks(Path(d))), blocks)
                r = self.run_tool('--check', '--mu', d)
                self.assertEqual(r.returncode, 0, r.stderr)
                r = self.run_tool('--mu', d)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertEqual(target.read_bytes(), include)
                target.write_bytes(include + b'\n')
                self.assertNotEqual(self.run_tool('--check', '--mu', d).returncode, 0)
                self.assertEqual(sum(p.is_file() for p in Path(d).rglob('*')), 2)  # no header either

    def test_a_folder_that_is_no_mu_tree_is_refused(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertNotEqual(self.run_tool('--mu', d).returncode, 0)
            self.assertEqual(list(Path(d).iterdir()), [])

    def test_every_block_is_off_without_its_word(self):
        """What the preprocessor leaves without the words is the text without blocks."""
        contract = generator.load_admission_contract()

        def plain(text):
            r = subprocess.run(['cc', '-E', '-P', '-x', 'c', '-'], input=text, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr)
            return r.stdout.split()
        base = plain(generator.render_asl_include(contract))
        for blocks in (generator.MU_BLOCKS[:1], generator.MU_BLOCKS[1:], generator.MU_BLOCKS):
            self.assertEqual(plain(generator.render_asl_include(contract, blocks)), base)


if __name__ == '__main__':
    unittest.main()
