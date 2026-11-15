"""Host-side contract of tools/bench-cam, exercised against a fake adb."""

import hashlib
import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOL = ROOT / "tools" / "bench-cam" / "bench_cam.py"

try:
    from PIL import Image
except ImportError:  # pragma: no cover - depends on the host python
    Image = None

FAKE_ADB = r'''#!/usr/bin/env python3
import json, os, re, sys
state_dir = os.environ["FAKE_ADB_DIR"]
mode = os.environ.get("FAKE_ADB_MODE", "ok")
args = sys.argv[1:]
with open(os.path.join(state_dir, "calls.log"), "a") as log:
    log.write(json.dumps(args) + "\n")
if args[:1] == ["devices"]:
    print("List of devices attached")
    if mode == "unauthorized":
        print("FAKE0001\tunauthorized")
    elif mode != "none":
        print("FAKE0001\tdevice")
    sys.exit(0)
if args[:2] != ["-s", "FAKE0001"]:
    sys.exit(1)
command, script = args[2], args[3]
jpeg = os.path.join(state_dir, "frame.jpg")
if command == "exec-out":
    sys.stdout.buffer.write(open(jpeg, "rb").read())
elif "am start-foreground-service" in script:
    print("Starting service: Intent { act=snap }")
elif script.startswith("cat ") and script.split()[1].endswith(".json"):
    request_id = os.path.basename(script.split()[1])[:-5]
    if mode == "fail":
        print(json.dumps({"id": request_id, "ok": False, "error": "camera device error 4"}))
    else:
        print(json.dumps({"id": request_id, "ok": True, "bytes": os.path.getsize(jpeg),
                          "width": 400, "height": 300, "iso": 100, "exposure_ns": 10000000,
                          "settled": True, "notes": []}))
elif script.startswith("getprop sys.user.0.ce_available"):
    print("true")
elif script.startswith("pm path"):
    print("package:/data/app/local.benchcam/base.apk")
'''


class BenchCamTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.base = Path(self.temp.name)
        self.home = self.base / "store"
        self.adb_dir = self.base / "adb"
        self.adb_dir.mkdir()
        fake = self.adb_dir / "adb"
        fake.write_text(FAKE_ADB, encoding="utf-8")
        fake.chmod(fake.stat().st_mode | stat.S_IXUSR)
        if Image is not None:
            buffer = io.BytesIO()
            Image.new("RGB", (400, 300), (10, 20, 200)).save(buffer, "JPEG")
            (self.adb_dir / "frame.jpg").write_bytes(buffer.getvalue())

    def run_tool(self, *args, mode="ok"):
        environment = dict(
            os.environ,
            BENCH_CAM_HOME=str(self.home),
            BENCH_CAM_ADB=str(self.adb_dir / "adb"),
            FAKE_ADB_DIR=str(self.adb_dir),
            FAKE_ADB_MODE=mode,
        )
        environment.pop("BENCH_CAM_SERIAL", None)
        return subprocess.run(
            [sys.executable, str(TOOL), *args], env=environment, capture_output=True, text=True, timeout=60
        )

    def calls(self):
        log = self.adb_dir / "calls.log"
        return [json.loads(line) for line in log.read_text().splitlines()] if log.exists() else []

    def test_missing_phone_is_a_distinct_failure(self):
        done = self.run_tool("snap", mode="none")
        self.assertEqual(2, done.returncode)
        self.assertIn("phone not connected", done.stderr)

    def test_unauthorised_phone_is_a_distinct_failure(self):
        done = self.run_tool("snap", mode="unauthorized")
        self.assertEqual(3, done.returncode)
        self.assertIn("not authorised", done.stderr)

    def test_failed_capture_reports_the_phone_reason_and_cleans_up(self):
        done = self.run_tool("snap", mode="fail")
        self.assertEqual(5, done.returncode)
        self.assertIn("camera device error 4", done.stderr)
        self.assertEqual([], list(self.home.glob("*.jpg")))
        self.assertTrue(any(call[-1].startswith("rm -f ") for call in self.calls()))

    @unittest.skipIf(Image is None, "Pillow is not installed for this python")
    def test_snap_stores_frame_prints_hash_and_deletes_phone_copy(self):
        self.home.mkdir()
        (self.home / "regions.json").write_text(json.dumps({"panel": [0.25, 0.0, 0.75, 0.5]}))
        done = self.run_tool("snap", "--label", "check", "--region", "panel")
        self.assertEqual(0, done.returncode, done.stderr)
        lines = done.stdout.splitlines()
        frame = Path(lines[0])
        self.assertEqual(self.home, frame.parent)
        self.assertRegex(frame.name, r"^\d{8}T\d{6}Z\.jpg$")
        self.assertEqual("sha256 " + hashlib.sha256(frame.read_bytes()).hexdigest(), lines[1])
        with Image.open(frame.with_name(frame.stem + ".panel.jpg")) as crop:
            self.assertEqual((200, 150), crop.size)
        sidecar = json.loads(frame.with_suffix(".json").read_text())
        self.assertEqual("check", sidecar["label"])
        removals = [call[-1] for call in self.calls() if call[-1].startswith("rm -f ")]
        self.assertEqual(1, len(removals))
        self.assertIn(".jpg", removals[0])
        self.assertTrue(all(call[:2] == ["-s", "FAKE0001"] or call == ["devices"] for call in self.calls()))

    def test_prune_removes_unlabelled_frames_before_labelled_ones(self):
        self.home.mkdir()
        (self.home / "config.json").write_text(json.dumps({"max_store_mb": 2, "min_free_mb": 0}))
        old = time.time() - 7200
        for name, label in (("20260101T000001Z", "keep"), ("20260101T000002Z", ""), ("20260101T000003Z", "")):
            (self.home / f"{name}.jpg").write_bytes(b"\0" * (1024 * 1024 + 4096))
            (self.home / f"{name}.json").write_text(json.dumps({"label": label}))
            os.utime(self.home / f"{name}.jpg", (old, old))
        done = self.run_tool("prune")
        self.assertEqual(0, done.returncode, done.stderr)
        self.assertEqual(["20260101T000001Z.jpg", "20260101T000003Z.jpg"], sorted(p.name for p in self.home.glob("*.jpg")))


if __name__ == "__main__":
    unittest.main()
