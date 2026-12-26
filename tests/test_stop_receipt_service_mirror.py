"""3085: Wom1StopReceipt is mirrored into the service key.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The RQ-1 checkpoint removes the bound devnode (w2-agxremove, DEVNODE_REMAINS
False), which deletes APPL0002's Device Parameters and the stop ring with
them, so the checkpoint could read only "no bugcheck". The ring is now written
to the service key too (it survives devnode removal); DriverEntry keeps the
service path before DxgkInitialize; without the device key the writer
continues the mirror's ring; the Unload backstop records a PDO-less entry.
RED on 3083 (602ebc3ca).
"""
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/render-admission/src"
BASE = "602ebc3ca"


def body(text, name):
    m = re.search(r"\b%s\s*\([^;{]*\)\s*\{" % re.escape(name), text)
    if not m:
        return ""
    depth, i = 0, m.end() - 1
    while i < len(text):
        depth += text[i] == "{"
        depth -= text[i] == "}"
        if depth == 0:
            return text[m.end():i]
        i += 1
    return ""


def errors(receipts, driver, lifecycle):
    out = []
    w = body(receipts, "AdmissionRecordStopReceipt")
    if "AdmissionOpenServiceKey(" not in w or w.count("ZwSetValueKey(") < 2:
        out.append("stop ring not mirrored to the service key")
    if "key != NULL ? key : service" not in w:
        out.append("no fallback to the mirror's ring without the device key")
    if "AdmissionRememberServicePath(RegistryPath)" not in driver or \
            driver.index("AdmissionRememberServicePath(RegistryPath)") > driver.index("DxgkInitialize(DriverObject"):
        out.append("service path not kept before DxgkInitialize")
    if "AdmissionRecordStopReceipt(NULL" not in body(lifecycle, "AdmissionDdiUnload"):
        out.append("Unload backstop records no entry")
    return out


class StopReceiptServiceMirror(unittest.TestCase):
    def test_mirror(self):
        self.assertEqual(errors((SRC / "receipts.c").read_text(), (SRC / "driver.c").read_text(),
                                (SRC / "lifecycle.c").read_text()), [])

    def test_red_on_3083(self):
        def old(name):
            r = subprocess.run(["git", "-C", str(ROOT), "show", "%s:drivers/apple-agx/render-admission/src/%s" % (BASE, name)],
                               capture_output=True, text=True)
            return r.stdout if r.returncode == 0 else None
        files = [old(n) for n in ("receipts.c", "driver.c", "lifecycle.c")]
        if None in files:
            self.skipTest("3083 source not available")
        self.assertIn("stop ring not mirrored to the service key", errors(*files))


if __name__ == "__main__":
    unittest.main()
