import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
CHECK = ROOT / "scripts/gpuva-abi-contract.py"


class GpuvaAbiPreflightTests(unittest.TestCase):
    def test_source_provides_abi_and_old_image_is_rejected(self):
        source = subprocess.run([sys.executable, str(CHECK), "source", str(ROOT)],
                                capture_output=True, text=True)
        self.assertEqual(source.returncode, 0, source.stderr)
        required = json.loads(source.stdout)
        self.assertEqual(required, {"gpuva_v5_version": 7,
                                    "arm_consumed_hvc": 19762})
        with tempfile.TemporaryDirectory() as tmp:
            package = Path(tmp) / "package.json"
            image = Path(tmp) / "m1n1-build-info.json"
            package.write_text(json.dumps({"package_build": 805}))
            stamp = subprocess.run([sys.executable, str(CHECK), "require",
                                    str(ROOT), str(package)],
                                   capture_output=True, text=True)
            self.assertEqual(stamp.returncode, 0, stamp.stderr)
            self.assertEqual(json.loads(package.read_text())["requires_m1n1_abi"],
                             required)
            image.write_text(json.dumps({"provides_abi": {
                "gpuva_v5_version": 6, "arm_consumed_hvc": 19762}}))
            old = subprocess.run([sys.executable, str(CHECK), "check",
                                  str(package), str(image)],
                                 capture_output=True, text=True)
            self.assertNotEqual(old.returncode, 0)
            image.write_text(json.dumps({"provides_abi": required}))
            matching = subprocess.run([sys.executable, str(CHECK), "check",
                                       str(package), str(image)],
                                      capture_output=True, text=True)
            self.assertEqual(matching.returncode, 0, matching.stderr)


if __name__ == "__main__":
    unittest.main()
