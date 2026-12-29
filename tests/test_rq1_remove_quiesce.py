"""RQ-1 (EXP3181): nothing of the KMD may run after its image is unloaded.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3181 bugchecked 0xD1 in <Unloaded_AppleAgxRend>+0x13240 =
AdmissionPoolReclaimDpc: explorer.exe still held a device, StopDevice refused
(DeviceCount 1), RemoveDevice refused in AdmissionGpuvaG3Stop (ProcessCount
1) before AdmissionMemoryPoolStop, dxgkrnl unloaded the image anyway, and the
armed reclaim KTIMER fired into freed code (MEMORY.DMP: pool Stopping 0,
TimerArmed 1).
1. AdmissionDdiRemoveDevice runs AdmissionRemoveQuiesce before any refusal
   (only the NULL-argument check may precede it); RED on 3079 56e48caa3.
2. AdmissionDdiUnload runs the same quiesce for a context RemoveDevice did
   not free (backstop).
3. Inventory: every KeInitializeTimer / KeInitializeDpc / IoAllocateWorkItem /
   ExAllocateTimer / PsCreateSystemThread in the KMD sources has an owner in
   OWNERS whose quiesce AdmissionRemoveQuiesce reaches. A new timer, DPC, work
   item or thread fails this test until it is added to the quiesce.
"""
from pathlib import Path
import re
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/render-admission/src"
LIFECYCLE = "drivers/apple-agx/render-admission/src/lifecycle.c"
BASE_3079 = "56e48caa3"
CREATORS = re.compile(r"\b(KeInitializeTimer(?:Ex)?|KeInitializeDpc|KeInitializeThreadedDpc|"
                      r"IoAllocateWorkItem|ExAllocateTimer|PsCreateSystemThread)\s*\(")

# (file, distinctive text of the creating statement) -> quiesce owner.
OWNERS = {
    ("lifecycle.c", "KeInitializeTimer(&runtime->Timer)"): "AdmissionStartPolicyQuiesce",
    ("lifecycle.c", "KeInitializeDpc(&runtime->Dpc, AdmissionStartPolicyDpc"): "AdmissionStartPolicyQuiesce",
    ("lifecycle.c", "runtime->WorkItem = IoAllocateWorkItem"): "AdmissionStartPolicyQuiesce",
    ("scanout_windows.c", "KeInitializeTimer(&runtime->VsyncTimer)"): "AdmissionScanoutQuiesce",
    ("scanout_windows.c", "KeInitializeDpc(&runtime->VsyncDpc"): "AdmissionScanoutQuiesce",
    ("mpo_windows.c", "KeInitializeDpc(&Context->MpoCommitDpc"): "AdmissionMpoCommitDpcStop",
    ("mpo_windows.c", "Context->MpoDeadlineTimer = ExAllocateTimer"): "AdmissionMpoCommitDpcStop",
    ("receipts.c", "KeInitializeDpc(&Context->MpoPublishDpc"): "AdmissionMpoPublishStop",
    ("receipts.c", "Context->MpoPublishWork = IoAllocateWorkItem"): "AdmissionMpoPublishStop",
    ("receipts.c", "receipts->WorkItem = IoAllocateWorkItem"): "AdmissionPagingReceiptsStop",
    ("pool_windows.c", "KeInitializeTimer(&pool->Timer)"): "AdmissionMemoryPoolQuiesce",
    ("pool_windows.c", "KeInitializeDpc(&pool->Dpc"): "AdmissionMemoryPoolQuiesce",
    ("pool_windows.c", "pool->Work = IoAllocateWorkItem"): "AdmissionMemoryPoolQuiesce",
    ("pool_windows.c", "pool->PrefillWork = IoAllocateWorkItem"): "AdmissionMemoryPoolQuiesce",
    ("pool_windows.c", "PsCreateSystemThread(&thread"): "AdmissionMemoryPoolQuiesce",
    ("paging_windows.c", "Context->PagingWorkItem = IoAllocateWorkItem"): "AdmissionPagingQuiesce",
    ("backend_platform_windows.c", "runtime->WorkItem = IoAllocateWorkItem"): "AdmissionPlatformRuntimeQuiesce",
    ("backend_platform_windows.c", "AdmissionJobThread, runtime"): "AdmissionPlatformRuntimeQuiesce",
    ("backend_platform_windows.c", "runtime->JobPollTimer = ExAllocateTimer"): "AdmissionPlatformRuntimeQuiesce",
    ("render_call_correlation_windows.c", "IoAllocateWorkItem(Context->PhysicalDeviceObject)"):
        "AdmissionRenderCorrelationStopWindows",
    # The external display is a layer in front of the panel's DDI: it ends its
    # own before the call goes on (test_external_display_ends_first).
    ("display_ext_pipe_windows.c", "KeInitializeDpc(&unit->Dpc"): "DexUnitStop",
    ("display_ext_pipe_windows.c", "KeInitializeDpc(&unit->TimerDpc"): "DexUnitStop",
    ("display_ext_pipe_windows.c", "KeInitializeTimer(&unit->Timer)"): "DexUnitStop",
    ("display_ext_pipe_windows.c", "unit->Tick = ExAllocateTimer"): "DexUnitStop",
    ("display_ext_pipe_windows.c", "PsCreateSystemThread(&thread"): "DexUnitStop",
}
# Not in the production G3 build (APPLE_AGX_SUBMIT_QUALIFICATION only); its
# owner is AdmissionPlatformDestroy's output-thread stop.
EXEMPT = {("backend_platform_windows.c", "AdmissionOutputThread, runtime")}
# What each owner must do, and how AdmissionRemoveQuiesce reaches it.
REACH = {
    "AdmissionStartPolicyQuiesce": None, "AdmissionScanoutQuiesce": None,
    "AdmissionMemoryPoolQuiesce": None, "AdmissionPagingQuiesce": None,
    "AdmissionPlatformRuntimeQuiesce": None, "AdmissionRenderCorrelationStopWindows": None,
    "AdmissionMpoCommitDpcStop": "AdmissionScanoutQuiesce",
    "AdmissionMpoPublishStop": "AdmissionScanoutQuiesce",
    "AdmissionPagingReceiptsStop": "AdmissionPagingQuiesce",
}


def function_body(source, name):
    m = re.search(r"\b%s\s*\([^;{]*\)\s*\{" % re.escape(name), source)
    if not m:
        return None
    depth, i = 0, m.end() - 1
    while i < len(source):
        if source[i] == "{":
            depth += 1
        elif source[i] == "}":
            depth -= 1
            if depth == 0:
                return source[m.end():i]
        i += 1
    return None


def all_sources():
    return {p.name: p.read_text(errors="replace") for p in sorted(SRC.glob("*.c"))}


def remove_errors(lifecycle):
    body = function_body(lifecycle, "AdmissionDdiRemoveDevice")
    if body is None:
        return ["AdmissionDdiRemoveDevice not found"]
    body = re.sub(r"/\*.*?\*/", " ", body, flags=re.S)
    q = body.find("AdmissionRemoveQuiesce(")
    if q < 0:
        return ["RemoveDevice does not quiesce"]
    returns = [m.start() for m in re.finditer(r"\breturn\b", body[:q])]
    if len(returns) != 1 or "STATUS_INVALID_PARAMETER" not in body[returns[0]:returns[0] + 60]:
        return ["a return precedes the quiesce in RemoveDevice"]
    return []


class RemoveQuiesce(unittest.TestCase):
    def test_remove_device_quiesces_first(self):
        self.assertEqual(remove_errors((ROOT / LIFECYCLE).read_text()), [])

    def test_red_on_3079(self):
        old = subprocess.run(["git", "-C", str(ROOT), "show", BASE_3079 + ":" + LIFECYCLE],
                             capture_output=True, text=True)
        if old.returncode != 0:
            self.skipTest("3079 source not available")
        self.assertEqual(remove_errors(old.stdout), ["RemoveDevice does not quiesce"])

    def test_unload_backstop(self):
        source = (ROOT / LIFECYCLE).read_text()
        unload = function_body(source, "AdmissionDdiUnload")
        self.assertIsNotNone(unload)
        self.assertIn("AdmissionLiveContext", unload)
        self.assertIn("AdmissionRemoveQuiesce(", unload)
        add = function_body(source, "AdmissionDdiAddDevice")
        self.assertIn("AdmissionLiveContext", add)
        remove = function_body(source, "AdmissionDdiRemoveDevice")
        free = remove.rfind("ExFreePoolWithTag(context")
        clear = remove.rfind("AdmissionLiveContext")
        self.assertTrue(0 <= clear < free, "the live pointer must be cleared before the free")

    def test_every_timer_dpc_workitem_thread_is_quiesced(self):
        sources = all_sources()
        unknown, found = [], set()
        for name, text in sources.items():
            for m in CREATORS.finditer(text):
                line_start = text.rfind("\n", 0, m.start()) + 1
                stmt_end = text.find(";", m.start())
                stmt = " ".join(text[line_start:stmt_end].split())
                key = next((k for k in OWNERS if k[0] == name and k[1] in stmt), None)
                if key is None and any(e[0] == name and e[1] in stmt for e in EXEMPT):
                    continue
                if key is None:
                    unknown.append("%s: %s" % (name, stmt))
                else:
                    found.add(key)
        self.assertEqual(unknown, [], "add these to the RQ-1 quiesce and OWNERS")
        self.assertEqual(sorted(set(OWNERS) - found), [], "stale OWNERS entries")
        joined = "\n".join(sources.values())
        quiesce = function_body(sources["lifecycle.c"], "AdmissionRemoveQuiesce")
        self.assertIsNotNone(quiesce)
        for owner, via in REACH.items():
            caller = quiesce if via is None else function_body(joined, via)
            self.assertIsNotNone(caller, via)
            self.assertIn(owner + "(", caller, "%s is not reached from AdmissionRemoveQuiesce" % owner)
        # Owners cancel and wait, not just free.
        for owner, tokens in {
            "AdmissionScanoutQuiesce": ("KeCancelTimer", "KeFlushQueuedDpcs", "Stopping"),
            "AdmissionMpoCommitDpcStop": ("ExDeleteTimer", "KeFlushQueuedDpcs"),
            "AdmissionMpoPublishStop": ("KeFlushQueuedDpcs", "KeWaitForSingleObject"),
            "AdmissionPagingQuiesce": ("PagingStopping", "KeWaitForSingleObject"),
            "AdmissionPlatformRuntimeQuiesce": ("Stopping", "JobThreadStop",
                                                "KeWaitForSingleObject", "ExDeleteTimer"),
            "AdmissionStartPolicyQuiesce": ("KeCancelTimer", "KeWaitForSingleObject"),
        }.items():
            body = function_body(joined, owner)
            self.assertIsNotNone(body, owner)
            for token in tokens:
                self.assertIn(token, body, "%s lacks %s" % (owner, token))
        pool = function_body(sources["pool_windows.c"], "AdmissionPoolQuiesceRuntime")
        for token in ("Stopping", "KeCancelTimer", "KeFlushQueuedDpcs", "WorkPending",
                      "AdmissionPoolParallelJoin"):
            self.assertIn(token, pool)

    def test_external_display_ends_first(self):
        """RemoveDevice of the layer ends every pipe before the panel's code, which
        may refuse, is called; and the end cancels and waits.  Only the panel's code
        ends its own vertical sync, which runs through the layer, so what that one
        reads is freed afterwards."""
        windows = (SRC / "display_ext_windows.c").read_text()
        pipe = (SRC / "display_ext_pipe_windows.c").read_text()
        self.assertIn("Initialization->DxgkDdiRemoveDevice = DexRemoveDevice;", windows)
        remove = function_body(windows, "DexRemoveDevice")
        order = [remove.index(t) for t in ("EndPipes(a)", "DexPanel->DxgkDdiRemoveDevice(Context)",
                                           "FreePipes(a)", "InterlockedExchangePointer(",
                                           "ExFreePoolWithTag(a,")]
        self.assertEqual(order, sorted(order))
        self.assertNotIn("return", remove[:order[4]])
        end = function_body(windows, "EndPipes")
        self.assertIn("i < units", end)
        self.assertIn("DexUnitStop(a->Unit[i])", end)
        stop = function_body(pipe, "DexUnitStop")
        order = [stop.index(t) for t in ("DexUnitEnd(Unit, 0)", "OsWaitInterrupt(Unit)",
                                         "KeCancelTimer(&Unit->Timer)",
                                         "ExDeleteTimer(tick, TRUE, TRUE, NULL)",
                                         "KeFlushQueuedDpcs()")]
        self.assertEqual(order, sorted(order))
        wait = function_body(pipe, "DexUnitEnd")
        self.assertIn("KeWaitForSingleObject(Unit->Thread", wait)
        self.assertIn("Until == 0 ? NULL", wait)  # 0: no limit

    def test_external_display_unload_backstop(self):
        """Without a removal: marked as gone first, ended, then the panel's code."""
        windows = (SRC / "display_ext_windows.c").read_text()
        self.assertIn("Initialization->DxgkDdiUnload = DexUnload;", windows)
        unload = function_body(windows, "DexUnload")
        order = [unload.index(t) for t in ("InterlockedExchange(&a->Gone, 1)", "EndPipes(a)",
                                           "DexPanel->DxgkDdiUnload()")]
        self.assertEqual(order, sorted(order))
        self.assertNotIn("return", unload)
        self.assertNotIn("FreePipes", unload)  # a coprocessor may still read it

    def test_timeout_pins_the_image(self):
        quiesce = function_body((ROOT / LIFECYCLE).read_text(), "AdmissionRemoveQuiesce")
        self.assertIn("ObReferenceObject(AdmissionDriverObject)", quiesce)
        self.assertNotIn("ObDereferenceObject(AdmissionDriverObject)", (ROOT / LIFECYCLE).read_text())
        driver = (SRC / "driver.c").read_text()
        self.assertLess(driver.index("AdmissionRememberDriverObject(DriverObject)"),
                        driver.index("DxgkInitialize(DriverObject"))


if __name__ == "__main__":
    unittest.main()
