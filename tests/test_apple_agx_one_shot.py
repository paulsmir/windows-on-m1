from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"


class AppleAgxOneShotTests(unittest.TestCase):
    def read(self, relative):
        return (WINDOWS / relative).read_text()

    def test_exact_versioned_private_token_is_shared_by_kmd_and_trigger(self):
        abi = self.read("include/apple_agx_one_shot_abi.h")
        self.assertIn("APPLE_AGX_ONE_SHOT_TOKEN_MAGIC", abi)
        self.assertIn("APPLE_AGX_ONE_SHOT_TOKEN_VERSION", abi)
        self.assertIn("APPLE_AGX_ONE_SHOT_EXPERIMENT_ID", abi)
        self.assertIn("APPLE_AGX_ONE_SHOT_CONTEXT_TOKEN", abi)
        self.assertIn("APPLE_AGX_ONE_SHOT_COLORFILL_BYTES 48u", abi)

    def test_one_shot_is_explicit_production_only_build_contract(self):
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")
        header = self.read("include/apple_agx_driver.h")
        self.assertIn("AppleAgxOneShotQualification", project)
        self.assertIn("APPLE_AGX_ONE_SHOT_QUALIFICATION=1", project)
        self.assertIn("[switch]$OneShotQualification", build)
        self.assertIn("OneShotQualification requires ProductionBackend", build)
        self.assertNotIn(
            "<AppleAgxOneShotQualification>true</AppleAgxOneShotQualification>",
            project,
        )
        diagnostics_inputs = header[: header.index(
            "#define APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS"
        )]
        self.assertNotIn("APPLE_AGX_ONE_SHOT_QUALIFICATION", diagnostics_inputs)

    def test_one_shot_compiles_the_real_startdevice_backend_path(self):
        adapter = self.read("src/adapter.c")
        self.assertIn("#if !defined(APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS)", adapter)
        self.assertIn("AppleAgxWindowsBackendStart(adapter)", adapter)
        self.assertIn("AppleAgxOneShotDisabled", adapter)
        self.assertIn("AppleAgxOneShotArmed", adapter)
        self.assertNotIn(
            "InterlockedExchange(&adapter->OneShotPhase, AppleAgxOneShotArmed)",
            adapter,
        )

    def test_kmd_admits_only_exact_token_and_never_flips_global_gdi_cap(self):
        context = self.read("src/device_context_windows.c")
        adapter = self.read("src/adapter.c")
        self.assertIn("AppleAgxOneShotTokenValid", context)
        self.assertIn(
            "TokenBytes != sizeof(APPLE_AGX_ONE_SHOT_CONTEXT_TOKEN)", context
        )
        self.assertIn("OneShotTestContext", context)
        self.assertIn("InterlockedCompareExchange", context)
        self.assertIn("SupportKernelModeCommandBuffer = 0", adapter)

    def test_render_gate_accepts_only_one_exact_colorfill(self):
        gdi = self.read("src/gdi_windows.c")
        self.assertIn("AppleAgxOneShotRenderValid", gdi)
        self.assertIn("APPLE_AGX_ONE_SHOT_COLORFILL_BYTES", gdi)
        self.assertIn("DXGK_GDIOP_COLORFILL", gdi)
        self.assertIn("DXGK_GDIROPCF_PATCOPY", gdi)
        self.assertIn("Command.ColorFill.NumSubRects == 0u", gdi)
        self.assertIn("context->OneShotAllocation", gdi)
        self.assertIn("context->OneShotRuntimeAllocation", gdi)
        render = gdi[
            gdi.index("_Use_decl_annotations_ NTSTATUS AppleAgxDdiRenderKm") :
            gdi.index("_Use_decl_annotations_ NTSTATUS AppleAgxDdiPatch")
        ]
        claim = render.index("AppleAgxOneShotRenderAccepted")
        allocation = render.index("context->OneShotAllocation")
        runtime = render.index("context->OneShotRuntimeAllocation")
        self.assertLess(claim, allocation)
        self.assertLess(claim, runtime)

    def test_patch_pins_exact_identity_before_fallible_translation(self):
        header = self.read("include/apple_agx_driver.h")
        gdi = self.read("src/gdi_windows.c")
        self.assertIn("AppleAgxOneShotPatchInProgress", header)
        self.assertIn("OneShotRuntimeAllocation", header)
        pin = gdi.index("AppleAgxOneShotPatchInProgress")
        translate = gdi.index("AppleAgxGdiApplyPatchLocation", pin)
        self.assertLess(pin, translate)
        self.assertIn("Patch->pAllocationList[0].hDeviceSpecificAllocation", gdi)
        self.assertNotIn("Patch->pAllocationList[0].hAllocation", gdi)
        self.assertIn("OneShotAllocation->RuntimeAllocation", gdi)

    def test_submit_records_exact_fence_only_after_queue_accept(self):
        scheduler = self.read("src/scheduler_windows.c")
        self.assertIn("UNREFERENCED_PARAMETER(Context)", scheduler)
        accept = scheduler.index("AppleAgxSubmissionQueueAccept")
        receipt = scheduler.index("AppleAgxOneShotRecordAcceptedFence", accept)
        unlock = scheduler.index("KeReleaseSpinLock", accept)
        self.assertLess(accept, receipt)
        self.assertLess(receipt, unlock)
        self.assertIn("AppleAgxOneShotRecordCompletedFence", scheduler)
        self.assertIn("AppleAgxOneShotRecordQuiescedRetirement", scheduler)

    def test_trigger_has_exactly_one_render_call_and_no_retry_loop(self):
        trigger = self.read("one-shot/apple_agx_one_shot.c")
        project = self.read("one-shot/AppleAgxOneShot.vcxproj")
        self.assertEqual(trigger.count("D3DKMTRender(&render)"), 1)
        self.assertNotIn("while (", trigger)
        self.assertNotIn("for (", trigger)
        self.assertIn("createContext.Flags.TestContext = 1", trigger)
        self.assertIn("render.Flags.RenderKm = 1", trigger)
        self.assertIn("destroy.Flags.SynchronousDestroy = 1", trigger)
        self.assertIn("destroy.Flags.AssumeNotInUse = 0", trigger)
        self.assertNotIn("|| render.QueuedBufferCount != 1u", trigger)
        self.assertIn("render.QueuedBufferCount", trigger)
        self.assertIn("destroyAllocationStatus", trigger)
        self.assertIn("destroyContextStatus", trigger)
        self.assertIn("destroyDeviceStatus", trigger)
        self.assertIn("closeAdapterStatus", trigger)
        self.assertIn("<LanguageStandard_C>stdc11</LanguageStandard_C>", project)

    def test_start_device_never_self_submits(self):
        adapter = self.read("src/adapter.c")
        start = adapter[adapter.index("AppleAgxDdiStartDevice") :]
        start = start[: start.index("AppleAgxDdiStopDevice")]
        self.assertNotIn("AppleAgxQueueSubmission", start)
        self.assertNotIn("AppleAgxBackendRuntimeSubmit", start)


if __name__ == "__main__":
    unittest.main()
