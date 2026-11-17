"""CAM-E0 tool against recorded J313 ADT blobs, through the real proxyclient
adt.py + LazyADT (the audio E0 tool crashed three times on live data; this
runs the camera one end to end before the bench).  Skips when the private
blobs or the proxy environment are not on this machine."""
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BASE = Path("/Volumes/pwdev/public_windows")
PY = BASE / "proxyenv/bin/python"
BLOBS = [BASE / ".local/experiments/EXP2417-wbt000c/private/adt-WBT000c-E.bin",
         BASE / ".local/experiments/EXP2426-wbt000d/private/adt-WBT000d-L.bin"]
TOOL = ROOT / "tools/aisp_e0_adt.py"


class AispE0Adt(unittest.TestCase):
    def test_iboot_map_matches_driver(self):
        c = (ROOT / "drivers/webcam/protocol/src/aisp_fwabi.c").read_text()
        c_map = {k: v for k, v in [(m[0], f"{m[1]}.{m[2]}") for m in
                                   re.findall(r'\{"(iBoot-[0-9.]+)", AISP_OS_FW_(\d+)_(\d+)\}', c)]}
        self.assertTrue(c_map)
        src = TOOL.read_text()
        py_map = dict(re.findall(r'"(iBoot-[0-9.]+)": "([0-9.]+)"', src))
        self.assertEqual(py_map, c_map)

    def test_recorded_blobs_end_to_end(self):
        if not PY.exists() or not all(b.exists() for b in BLOBS):
            self.skipTest("proxy environment or recorded ADT blobs not present")
        for blob in BLOBS:
            with tempfile.TemporaryDirectory() as tmp:
                out = Path(tmp) / "e0.json"
                run = subprocess.run([str(PY), "-I", str(TOOL), "--adt-blob", str(blob), "--out", str(out)],
                                     capture_output=True, text=True, timeout=120)
                self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                r = json.loads(out.read_text())
            self.assertEqual(r["failures"], [])
            self.assertTrue(r["isp_path"].endswith("/arm-io/isp"))
            self.assertEqual(r["isp_interrupts"][0], 246)
            self.assertEqual(r["dart_interrupts"][0], 251)
            self.assertEqual(len(r["segments"]), 2)
            self.assertEqual(r["os_firmware"], "13.5")
            self.assertGreater(len(r["dart_reg"]), 5)
            self.assertIsNone(r["pmgr"])  # offline: no PMGR access


if __name__ == "__main__":
    unittest.main()
