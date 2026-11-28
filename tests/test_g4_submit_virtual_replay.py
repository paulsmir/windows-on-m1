"""Replay G4 virtual submit queueing and WDDM-compatible rejection paths."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "drivers/apple-agx/render-admission/src/gpuva_g3_windows.c"
PAGING = ROOT / "drivers/apple-agx/render-admission/src/gpuva_g3_paging_windows.c"


def function_body(source, name):
    matches = list(re.finditer(
        r"(?m)^(?:_Use_decl_annotations_\s+)?(?:static\s+)?"
        r"(?:NTSTATUS|BOOLEAN|ULONG|unsigned int|int|void|VOID|ADMISSION_G3_PRIVATE_SCENE \*)\s*" + name +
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


def production_parse_flags(production):
    """The G3 file's own parse-flag functions and the macro render_ov5.h binds to
    them. Without this the replay compiled the submit and BeginJob paths with the
    shared header's default ADMISSION_G4_RENDER_PARSE_FLAGS (0u), so a flag the
    KMD passes never reached the replay (EXP3035: C10's KMD_SCENE_ONLY on the
    BeginJob reparse of the bound v2 image refused every native render)."""
    names = [n for n in ("AdmissionG4RenderParseFlags", "AdmissionG4BoundRenderParseFlags")
             if re.search(r"\b%s\s*\(ADMISSION_CONTEXT" % n, production)]
    # replay_kmd_scene_only: 1 = exactly the production flags (the v3 private-scene sections); 0 = the
    # KMD_SCENE_ONLY bit stripped for the pre-C10 v2 fixtures, which the G3 path now refuses at submit.
    return ("static int replay_kmd_scene_only;\n" +
            "\n".join(function_body(production, n) for n in names) +
            "\n#undef ADMISSION_G4_RENDER_PARSE_FLAGS\n"
            "#define ADMISSION_G4_RENDER_PARSE_FLAGS(adapter) (AdmissionG4RenderParseFlags(adapter) & "
            "(replay_kmd_scene_only ? ~0u : ~APPLE_AGX_G4_PARSE_KMD_SCENE_ONLY))\n")


def replay_functions(production):
    branches = production.split("/* Branch IDs are a stable diagnostic ABI", 1)[1]
    branches = "enum {" + branches.split("enum {", 1)[1].split("};", 1)[0] + "};"
    functions = branches + "\n" + "\n".join(function_body(production, name) for name in (
        "AdmissionG4SubmitReject", "AdmissionGpuvaG3PrivatePreempt",
        "AdmissionG3PrivateSlotPreempted", "AdmissionG3PrivateSlotCancelled",
        "AdmissionG4GraphAccess", "AdmissionG4LogicalEnvelopeAccess",
        "AdmissionG4GraphAccessTyped", "AdmissionG3PresentSurfaceBytes", "AdmissionG3PresentAccessible", "AdmissionG4FindPrivateScene","AdmissionG4FindPrivateResubmission","AdmissionG4ResubmissionRefusal","AdmissionG4PrivateGraphAccess","AdmissionG4PrivateGeometry","AdmissionG4PrivateUnqueue","AdmissionGpuvaG3PrivateContextBusy",
        "AdmissionG4SnapshotFailure", "AdmissionG4OutputInLocal", "AdmissionG4ResolveOutput",
        "AdmissionG4PreflightLocked", "AdmissionGpuvaG4PreflightEscape",
        "AdmissionGpuvaG3PrivateCancel", "AdmissionG4PendingAdmissibleWhy", "AdmissionG4PendingAdmissible", "AdmissionG4RequeueAdmissible", "AdmissionG4SubmitAwait",
        "AdmissionG4CapturePrepareLocked", "AdmissionG4PendingQueue", "AdmissionG4PendingBindHead",
        "AdmissionG4PendingDropLocked",
        "AdmissionJobAheadFillLocked", "AdmissionG4PendingPrebindHead",
        "AdmissionG4PendingAheadPromoteLocked", "AdmissionG4PendingAheadUnbind",
        "AdmissionG4SubmitComputeLocked",
        "AdmissionG4SubmitVirtualEnvelope",
        "AdmissionG3OutputMatchesLocalFor", "AdmissionG3OutputAccessibleFor", "AdmissionGpuvaG3BeginJobAs", "AdmissionGpuvaG3BeginJob", "AdmissionGpuvaG3PendingManager", "AdmissionG4SubmitTouch",
        "AdmissionDdiSubmitCommandVirtualInner",
        "AdmissionDdiSubmitCommandVirtual"))
    functions = (function_body(production, "AdmissionG4SubmitRejectDetail") + "\n" +
                 production_parse_flags(production) + functions)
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
            binary = tmp / "replay"
            subprocess.run([
                os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra",
                "-Werror", "-fsanitize=address,undefined", "-DREPLAY_JOB_AHEAD", "-I", str(tmp),
                "-I", str(ROOT / "drivers/apple-agx/shared/include"),
                "-I", str(ROOT / "drivers/apple-agx/render-admission/include"),
                str(ROOT / "tests/g4_submit_virtual_replay.c"),
                str(ROOT / "drivers/apple-agx/render-admission/src/render_job_ahead.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_g4_submit.c"),
                str(ROOT / "drivers/apple-agx/shared/src/apple_agx_scheduler.c"),
                "-o", str(binary),
            ], check=True)
            subprocess.run([str(binary)], check=True, timeout=10)
