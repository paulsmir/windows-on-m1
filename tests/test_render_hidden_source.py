"""A hidden source: black on the panel, its flips still end (EXP3273).

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: DCP scanning a surface that
dxgkrnl may move or free after SetVidPnSourceVisibility(FALSE); a flip to a
hidden source accepted and never reported, which ends in a GPU timeout two
seconds later; a picture shown again from an allocation that is gone; a show
that finds the present gate taken and is forgotten.
"""
import subprocess
import tempfile
import unittest
from pathlib import Path

import test_scanout_vsync_replay as replay
from test_scanout_vsync_replay import ROOT, function

RENDER = ROOT / "drivers/apple-agx/render-admission"
REAL = (
    "static VOID AdmissionScanoutSetNextMpo(",
    "static VOID AdmissionScanoutTakeNextMpo(",
    "_Use_decl_annotations_ VOID AdmissionScanoutTagMpoFlipSet(",
    "_Use_decl_annotations_ VOID AdmissionScanoutClearMpoFlip(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutSetVisible(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoPlaneOffSet(",
    "static NTSTATUS AdmissionScanoutMpoQueueHeld(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoCommit(",
    "static NTSTATUS AdmissionScanoutDeferPresent(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueuePresent(",
)


class HiddenSourceTests(unittest.TestCase):
    def test_recorded_order_on_one_and_two_planes(self):
        source = (RENDER / "src/scanout_windows.c").read_text()
        scenario = (ROOT / "tests/fixtures/hidden_source_scenarios.c").read_text()
        scenario = scenario.replace(
            "/*REAL*/", "\n".join(function(source, name) for name in REAL))
        for planes in ("1", "2"):
            replay.compile_and_run(scenario, [planes])

    def test_ddi_wiring(self):
        display = (RENDER / "src/display.c").read_text()
        body = function(display, "_Use_decl_annotations_ NTSTATUS AdmissionDdiSetVidPnSourceVisibility(")
        self.assertLess(body.index("context->SourceVisible = TRUE;"),
                        body.index("AdmissionScanoutSetVisible("))
        scanout = (RENDER / "src/scanout_windows.c").read_text()
        commit = function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutCommit(")
        self.assertIn("AdmissionScanoutDropHeld(runtime);", commit)
        self.assertEqual(scanout.count('L"Wom1BlackOnHide", 1u'), 1)
        destroy = function((RENDER / "src/allocation_windows.c").read_text(),
                           "_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyAllocation(")
        self.assertLess(destroy.index("AdmissionScanoutForget("),
                        destroy.index("AdmissionDestroyAllocationImpl("))
        paging = function((RENDER / "src/paging_windows.c").read_text(),
                          "_Use_decl_annotations_ NTSTATUS AdmissionDdiBuildPagingBuffer(")
        self.assertLess(paging.index("AdmissionScanoutForget("),
                        paging.index("AdmissionBuildPagingBuffer(Adapter"))
        self.assertIn('L"Wom1HiddenSourceReceipt"', (RENDER / "src/receipts.c").read_text())


if __name__ == "__main__":
    unittest.main()
