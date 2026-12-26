"""A hidden source: black on the panel, its flips still end (EXP3273).

WHAT REAL BUG OR INVARIANT THESE TESTS CATCH: DCP scanning a surface that
dxgkrnl may move or free after SetVidPnSourceVisibility(FALSE); a flip to a
hidden source accepted and never reported, which ends in a GPU timeout two
seconds later; a picture shown again from an allocation that is gone; a show
that finds the present gate taken and is forgotten; a panel that stays black
because dxgkrnl flips after a wake and never calls the visibility DDI.
"""
import re
import unittest
from pathlib import Path

import test_scanout_vsync_replay as replay
from test_render_mpo_slot1_retire import typedef
from test_scanout_vsync_replay import ROOT, function

RENDER = ROOT / "drivers/apple-agx/render-admission"
SCANOUT = (
    "static VOID AdmissionScanoutSetNextMpo(",
    "static VOID AdmissionScanoutTakeNextMpo(",
    "_Use_decl_annotations_ VOID AdmissionScanoutTagMpoFlipSet(",
    "_Use_decl_annotations_ VOID AdmissionScanoutClearMpoFlip(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoPlaneOffSet(",
    "_Use_decl_annotations_ VOID AdmissionScanoutMpoAllPlanesOff(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoPlaneOff(",
    "_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoScaledSource(",
    "_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoModeMap(",
    "_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoPool(",
    "_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoGateFree(",
    "_Use_decl_annotations_ BOOLEAN AdmissionScanoutMpoSlot1MayShow(",
    "static NTSTATUS AdmissionScanoutMpoQueueHeld(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutMpoCommit(",
    "static BOOLEAN AdmissionScanoutPrimaryRecord(ADMISSION_CONTEXT *Context,\n                                             APPLE_AGX_SCANOUT_LAYER *Record) {",
    "static VOID AdmissionScanoutMpoRetireSlot1(ADMISSION_CONTEXT *Context,\n                                           ULONG Stage) {",
    "_Use_decl_annotations_ static BOOLEAN AdmissionScanoutVisibleSync(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutSetVisible(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutCommit(",
    "static NTSTATUS AdmissionScanoutDeferPresent(",
    "_Use_decl_annotations_ NTSTATUS AdmissionScanoutQueuePresent(",
)
SET3 = (
    "static ULONG AdmissionMpoFormatClass(",
    "static ADMISSION_MPO_RECT AdmissionMpoRect(",
    "static VOID AdmissionMpoPlaneInput(",
    "static VOID AdmissionMpoInput(",
    "static BOOLEAN AdmissionMpoPlaneScaled(",
    "static NTSTATUS AdmissionMpoBusyNote(",
    "static VOID AdmissionMpoNoteForm(",
    "static VOID AdmissionMpoSet3TableRefusal(",
    "static VOID AdmissionMpoSet3Quality(",
    "static VOID AdmissionMpoCompletionAdd(",
    "static VOID AdmissionMpoRefuseSet3(",
    "static NTSTATUS AdmissionMpoApply(",
    "_Use_decl_annotations_ NTSTATUS AdmissionMpoSetVidPnSourceAddress3(",
    "_Use_decl_annotations_ VOID AdmissionMpoCommitPendingSource(",
    "static BOOLEAN AdmissionMpoCommitSync(",
)


def real_planes(shim):
    """The replay shim with the driver's own plane state instead of stand-ins."""
    header = (RENDER / "include/render_admission.h").read_text()
    names = ("CLIP_ROW", "CLIP_SAMPLE", "RECEIPT", "COMPLETION", "PLANE_STATE")
    types = "\n".join(re.findall(
        r"^#define ADMISSION_MPO_(?:RECEIPT_REASONS|CLIP_\w+|TIMING_(?:SET3|COMMIT)_\w+|RETIRE_STAGE_\w+|FORM_\w+) \w+",
        header, re.M))
    types += "\n" + "\n".join(typedef(header, "ADMISSION_MPO_" + n) for n in names)
    def once(old, new):
        nonlocal shim
        assert shim.count(old) == 1, old
        shim = shim.replace(old, new)
    once('#include "apple_agx_vsync.h"\n', '#include "apple_agx_vsync.h"\n#include "mpo_layers.h"\n#include "mpo_hold.h"\ntypedef unsigned UINT;\n')
    once("typedef struct { ULONG Count; ULONG LayerIndex[2]; ULONGLONG PresentId[2]; } ADMISSION_MPO_COMPLETION;", types)
    shim, n = re.subn(r"struct\{volatile LONG Slot1Retires.*?\}Mpo;", "ADMISSION_MPO_RECEIPT Mpo;", shim, flags=re.S)
    assert n == 1
    once("struct{ULONG Valid;}MpoHold;",
         "ADMISSION_MPO_HOLD MpoHold;ADMISSION_MPO_PLANE_STATE MpoHoldNext[2];KDPC MpoCommitDpc;"
         "volatile LONG MpoCommitDpcReady,MpoLastCommitSource;LONGLONG MpoHoldFirstQpc;"
         "volatile LONG64 MpoLastVsyncQpc,MpoLastCommitQpc;ADMISSION_MPO_SCRATCH_STATE MpoScratch;"
         "ULONGLONG MpoScratchPoolOffset;unsigned char*MpoScratchCpu;int CommittedFormat;")
    once("struct{ULONG Valid,Enabled;HANDLE hAllocation;}MpoPlanes[2];", "ADMISSION_MPO_PLANE_STATE MpoPlanes[2];")
    once("static VOID AdmissionMpoHoldClear(void *Hold) { (void)Hold; } /* HOLD-1 (mpo_hold.c) */", "")
    once("{ (void)Context; if (Latch) ++commit_latch_calls;",
         "{ if (Context->MpoHold.Valid) Context->MpoCommitDpc.Queued = 1; if (Latch) ++commit_latch_calls;")
    return shim


class HiddenSourceTests(unittest.TestCase):
    def test_recorded_order_on_one_and_two_planes(self):
        source = (RENDER / "src/scanout_windows.c").read_text()
        set3 = (RENDER / "src/mpo_windows.c").read_text()
        header = (RENDER / "include/render_admission.h").read_text()
        real = "\n".join(re.findall(r"^#define ADMISSION_SCANOUT_(?:RETIRE_WAIT_MS|BLACK_WAIT_MS|SHOW_DELAY\w*) \w+", source + header, re.M))
        real += "\n" + typedef(source, "ADMISSION_SCANOUT_VISIBLE_ARGS")
        for text, names in ((source, SCANOUT), (set3, SET3)):
            real += "\n" + "\n".join(function(text, name) for name in names)
        scenario = (ROOT / "tests/fixtures/hidden_source_scenarios.c").read_text().replace("/*REAL*/", real)
        for planes in ("1", "2"):
            replay.compile_and_run(scenario, [planes], real_planes,
                                   [RENDER / f"src/{n}.c" for n in ("mpo_contract", "mpo_layers", "mpo_hold")])

    def test_ddi_wiring(self):
        display = (RENDER / "src/display.c").read_text()
        body = function(display, "_Use_decl_annotations_ NTSTATUS AdmissionDdiSetVidPnSourceVisibility(")
        self.assertLess(body.index("context->SourceVisible = TRUE;"),
                        body.index("AdmissionScanoutSetVisible("))
        scanout = (RENDER / "src/scanout_windows.c").read_text()
        commit = function(scanout, "_Use_decl_annotations_ NTSTATUS AdmissionScanoutCommit(")
        self.assertIn("AdmissionScanoutDropHeld(runtime);", commit)
        self.assertEqual(scanout.count('L"Wom1BlackOnHide", 1u'), 1)
        self.assertEqual(scanout.count('L"Wom1ShowAfterFlipMs", ADMISSION_SCANOUT_SHOW_DELAY_MS'), 1)
        destroy = function((RENDER / "src/allocation_windows.c").read_text(),
                           "_Use_decl_annotations_ NTSTATUS AdmissionDdiDestroyAllocation(")
        self.assertLess(destroy.index("AdmissionScanoutForget("),
                        destroy.index("AdmissionDestroyAllocationImpl("))
        paging = function((RENDER / "src/paging_windows.c").read_text(),
                          "_Use_decl_annotations_ NTSTATUS AdmissionDdiBuildPagingBuffer(")
        self.assertLess(paging.index("AdmissionScanoutForget("),
                        paging.index("AdmissionBuildPagingBuffer(Adapter"))
        # A wake may have no display DDI after its flip: the periodic writer too.
        receipts = (RENDER / "src/receipts.c").read_text()
        self.assertEqual(receipts.count('L"Wom1HiddenSourceReceipt"'), 1)
        for name in ("void AdmissionRecordDisplayModes(", "void AdmissionRecordMpo("):
            self.assertIn("AdmissionWriteHiddenSource(Context, key);",
                          function(receipts, "_Use_decl_annotations_ " + name))


if __name__ == "__main__":
    unittest.main()
