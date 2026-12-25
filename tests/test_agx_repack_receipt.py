"""Catch the EXP1506 stale INF/CAT receipt, refuse changed compiled binaries, and catch a receipt that leaves out a
file of the package: the ARM64 and x64 UMDs of the forwarder package were in no receipt of the fixed list."""
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from test_package_file_lists import FULL, INF, patched_inf, repack


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class RepackReceiptTests(unittest.TestCase):
    def package(self, root, inf, files):
        built = {repack.SYS: b'sys', repack.UMD: b'arm64 umd', repack.INF: b'old inf', repack.CATALOG: b'old cat'}
        for name in files:
            (root / name).write_bytes(name.encode())
        (root / repack.SYS).write_bytes(b'sys')
        (root / (repack.UMD_ARM64 if repack.UMD_ARM64 in files else repack.UMD)).write_bytes(b'arm64 umd')
        (root / repack.INF).write_text(inf)
        (root / repack.CATALOG).write_bytes(b'signed cat')
        (root / 'arm64-build.log').write_bytes(b'build')
        raw = root / 'raw.json'
        raw.write_text(json.dumps({'ArtifactSha256': {k: hashlib.sha256(v).hexdigest() for k, v in built.items()},
                                   'BuildLogSha256': sha(root / 'arm64-build.log'), 'SourceCommit': 'source'}))
        return raw

    def check(self, inf, files, count):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            raw = self.package(root, inf, files)
            original = raw.read_bytes()
            output = root / 'final.json'
            repack.finalize(raw, root, output, 'reviewed repack')
            receipt = json.loads(output.read_text())
            names = set(files) | {repack.INF, repack.CATALOG}
            self.assertEqual(len(names), count)
            self.assertEqual(receipt['ArtifactSha256'], {name: sha(root / name) for name in names})
            self.assertEqual(receipt['Repackage']['BuiltArtifactSha256'], json.loads(original)['ArtifactSha256'])
            self.assertEqual(raw.read_bytes(), original)
            self.assertEqual(receipt['SourceCommit'], 'source')
            with self.assertRaisesRegex(ValueError, 'already exists'):
                repack.finalize(raw, root, output, 'reviewed repack')
            refused = root / 'refused.json'
            (root / 'Foreign.dll').write_bytes(b'x')
            with self.assertRaisesRegex(ValueError, 'does not copy: Foreign.dll'):
                repack.finalize(raw, root, refused, 'reviewed repack')
            (root / 'Foreign.dll').unlink()
            for name in (repack.SYS, repack.UMD_ARM64 if repack.UMD_ARM64 in files else repack.UMD):
                kept = (root / name).read_bytes()
                (root / name).write_bytes(b'foreign binary')
                with self.assertRaisesRegex(ValueError, 'built binary changed'):
                    repack.finalize(raw, root, refused, 'reviewed repack')
                (root / name).write_bytes(kept)
            self.assertFalse(refused.exists())

    def test_build_stage_package(self):
        self.check(INF, repack.inf_copied_files(INF), 6)

    def test_forwarder_package_with_the_64_bit_opengl_icds(self):
        self.check(patched_inf(), FULL, 11)


if __name__ == '__main__':
    unittest.main()
