"""Replay G4 virtual submit queueing and WDDM-compatible rejection paths."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "drivers/apple-agx/render-admission/src/gpuva_g3_windows.c"
GDI = ROOT / "drivers/apple-agx/render-admission/src/gdi_windows.c"
PAGING = ROOT / "drivers/apple-agx/render-admission/src/gpuva_g3_paging_windows.c"


def function_body(source, name):
    matches = list(re.finditer(
        r"(?m)^(?:_Use_decl_annotations_\s+)?(?:static\s+)?"
        r"(?:NTSTATUS|BOOLEAN|UINT|ULONG|int|void|VOID|ADMISSION_G3_PRIVATE_SCENE \*)\s*" + name +
        r"\s*\([^;]*?\)\s*\{", source, re.S))
    if not matches:
        raise AssertionError(f"missing production function {name}")
    match = matches[-1]
    depth = 1
    pos = match.end()
    while depth:
        if source[pos] == "{":
            depth += 1
        elif source[pos] == "}":
            depth -= 1
        pos += 1
    return source[source.rfind("\n", 0, match.start()) + 1:pos]


def replay_functions(production):
    branches = production.split("/* Branch IDs are a stable diagnostic ABI", 1)[1]
    branches = "enum {" + branches.split("enum {", 1)[1].split("};", 1)[0] + "};"
    functions = branches + "\n" + "\n".join(function_body(production, name) for name in (
        "AdmissionG4SubmitReject", "AdmissionGpuvaG3PrivatePreempt",
        "AdmissionG3PrivateSlotPreempted", "AdmissionG3PrivateSlotCancelled",
        "AdmissionG4GraphAccess", "AdmissionG4LogicalEnvelopeAccess",
        "AdmissionG4GraphAccessTyped", "AdmissionG3PresentSurfaceBytes", "AdmissionG3GdiReach", "AdmissionG3GdiArenaProven", "AdmissionG3GdiProve", "AdmissionG3GdiBouncePlan", "AdmissionG3GdiBounceBegin", "AdmissionG3GdiBounceUndo", "AdmissionG3GdiBounceEnd", "AdmissionG3PresentAccessible", "AdmissionG4FindPrivateScene","AdmissionG4FindPrivateResubmission","AdmissionG4ResubmissionRefusal","AdmissionG4PrivateGraphAccess","AdmissionG4PrivateGeometry","AdmissionG4PrivateUnqueue","AdmissionGpuvaG3PrivateContextBusy",
        "AdmissionG4SnapshotFailure", "AdmissionG4OutputInLocal", "AdmissionG4ResolveOutput",
        "AdmissionG4PreflightLocked", "AdmissionGpuvaG4PreflightEscape",
        "AdmissionGpuvaG3PrivateCancel", "AdmissionG4PendingAdmissibleWhy", "AdmissionG4PendingAdmissible", "AdmissionG4RequeueAdmissible", "AdmissionG4SubmitAwait",
        "AdmissionG4CapturePrepareLocked", "AdmissionG4PendingQueue", "AdmissionG4BindPresent", "AdmissionG4PendingBindHead",
        "AdmissionG4PendingDropLocked",
        "AdmissionJobAheadFillLocked", "AdmissionG4PendingPrebindHead",
        "AdmissionG4PendingAheadPromoteLocked", "AdmissionG4PendingAheadUnbind",
        "AdmissionG4SubmitComputeLocked",
        "AdmissionG4SubmitVirtualEnvelope",
        "AdmissionG3OutputMatchesLocalFor", "AdmissionG3OutputAccessibleFor", "AdmissionGpuvaG3BeginJobAs", "AdmissionGpuvaG3BeginJob", "AdmissionGpuvaG3PendingManager", "AdmissionG4SubmitTouch",
        "AdmissionG3QueuePresentCompute", "AdmissionG3SubmitGdiCpu", "AdmissionG3SubmitGdi",
        "AdmissionDdiSubmitCommandVirtualInner",
        "AdmissionG3AcceptGdiContext", "AdmissionDdiSubmitCommandVirtual"))
    functions = function_body(production, "AdmissionG4SubmitRejectDetail") + "\n" + \
        function_body(production, "AdmissionG4RecordRefusal") + "\n" + functions
    return functions


class G4SubmitVirtualReplay(unittest.TestCase):
    def test_64k_replacement_overwrites_old_cpu_shadow(self):
        # M2-a: 64K updates publish their 4K envelope over the old shadow
        # (g3_system_lifetime_cases.c checks the entries and the 64K unmap).
        update = function_body(PAGING.read_text(), "AdmissionG3UpdateLeaf")
        self.assertNotIn("InvalidateLogical", update)
        self.assertEqual(update.count("RtlCopyMemory(shadow->LogicalPtes + first"), 2)

    def test_native_submit_queues_only_after_graph_and_image_bind(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
        A refused graph access must identify its logical allocation and copied
        paging metadata without borrowing a collided/foreign process record;
        the submission must still fail before any GPU dispatch.
        """
        functions = replay_functions(SOURCE.read_text())
        with tempfile.TemporaryDirectory(prefix="g4-submit-virtual-") as tmp:
            tmp = Path(tmp)
            (tmp / "g4_submit_virtual_functions.inc").write_text(functions)
            gdi = GDI.read_text()
            lookup = "typedef struct _ADMISSION_GDI_LOOKUP {" + gdi.split(
                "typedef struct _ADMISSION_GDI_LOOKUP {", 1)[1].split("} ADMISSION_GDI_LOOKUP;", 1)[0] + \
                "} ADMISSION_GDI_LOOKUP;\n"
            (tmp / "gdi_render_functions.inc").write_text(lookup + "\n".join(
                function_body(gdi, name) for name in (
                    "AdmissionGdiOpenValid", "AdmissionGdiLookupSurface", "AdmissionDdiRenderGdi")))
            binary = tmp / "replay"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined", "-DREPLAY_JOB_AHEAD", "-DREPLAY_GDI", "-I", str(tmp),
                "-I", str(ROOT / "tests"),
                "-I", str(ROOT / "drivers/apple-agx/shared/include"),
                "-I", str(ROOT / "drivers/apple-agx/render-admission/include"),
                str(ROOT / "tests/g4_submit_virtual_replay.c"),
                str(ROOT / "drivers/apple-agx/render-admission/src/render_job_ahead.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_g4_submit.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_scheduler.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_gdi_job.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_cdm.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)
