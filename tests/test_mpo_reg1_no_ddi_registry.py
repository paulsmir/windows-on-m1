"""MPO-REG-1: no MPO receipt registry write on DWM's present or Check3 thread.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Owner report 2026-12-17: the taskbar repaints late and in jerks while switching
virtual desktops. One candidate is synchronous registry I/O on DWM's threads:
DxgkDdiPresent ran AdmissionRecordMpoPeriodic (Wom1MpoReceipt 1968 B +
Wom1MpoTiming 8208 B + the gate receipt, IoOpenDeviceRegistryKey/WriteBinary)
once a second, and Check3 ran AdmissionRecordMpo on every answer change.
Retired before for paging DDIs (3064, test_paging_ddi_no_registry_io).
Both now queue the existing publish work item (AdmissionQueueMpoPublish: one in
flight, at most one a second). The only remaining direct writer outside the
worker is the display-modes receipt, which runs on VidPn commits (mode sets).
RED on 3083 (602ebc3ca).
"""
from pathlib import Path
import re
import subprocess
import unittest

from test_paging_ddi_no_registry_io import function

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/render-admission/src"
BASE = "602ebc3ca"
WRITERS = ("AdmissionRecordMpo(", "AdmissionRecordMpoPeriodic(")


def errors(callbacks, mpo, sources):
    out = []
    for text, name in ((callbacks, "AdmissionDdiPresent"), (mpo, "AdmissionMpoCheckAnswer")):
        body = function(text, name)
        if any(w in body for w in WRITERS):
            out.append("%s writes the MPO receipt synchronously" % name)
        if "AdmissionQueueMpoPublish(" not in body:
            out.append("%s does not queue the MPO publish" % name)
    for fname, text in sources.items():
        if fname == "receipts.c":
            continue
        for w in WRITERS:
            for m in re.finditer(re.escape(w), text):
                line = text[text.rfind("\n", 0, m.start()) + 1:text.find("\n", m.start())]
                if "AdmissionRecordDisplayModes" in fname or line.strip().startswith(("/*", "*")):
                    continue
                out.append("%s: direct MPO receipt write: %s" % (fname, line.strip()))
    return out


class MpoReg1(unittest.TestCase):
    def test_no_synchronous_mpo_receipt_on_dwm_threads(self):
        sources = {p.name: p.read_text(errors="replace") for p in SRC.glob("*.c")}
        self.assertEqual(errors(sources["callbacks.c"], sources["mpo_windows.c"], sources), [])
        # The worker still publishes the same receipt at the same cadence.
        worker = function(sources["receipts.c"], "AdmissionMpoPublishWorker")
        self.assertIn("AdmissionRecordMpoPeriodic(", worker)
        queue = function(sources["receipts.c"], "AdmissionQueueMpoPublish")
        self.assertIn("10000000LL", queue)
        self.assertIn("MpoPublishQueued", queue)

    def test_red_on_3083(self):
        def old(path):
            r = subprocess.run(["git", "-C", str(ROOT), "show", BASE + ":" + path],
                               capture_output=True, text=True)
            return r.stdout if r.returncode == 0 else None
        cb = old("drivers/apple-agx/render-admission/src/callbacks.c")
        mpo = old("drivers/apple-agx/render-admission/src/mpo_windows.c")
        if cb is None or mpo is None:
            self.skipTest("3083 source not available")
        found = errors(cb, mpo, {"callbacks.c": cb, "mpo_windows.c": mpo})
        self.assertIn("AdmissionDdiPresent writes the MPO receipt synchronously", found)
        self.assertIn("AdmissionMpoCheckAnswer writes the MPO receipt synchronously", found)


if __name__ == "__main__":
    unittest.main()
