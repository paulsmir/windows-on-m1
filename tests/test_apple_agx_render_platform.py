from pathlib import Path
import unittest


ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / "drivers" / "apple-agx" / "render-admission"


class AppleAgxRenderPlatformTests(unittest.TestCase):
    def test_external_render_materializes_firmware_queue_image_before_mapping(self):
        platform = (RENDER / "src" / "backend_platform_windows.c").read_text()
        prepare = platform.index("AppleAgxInitdataMemoryPrepareBroker(")
        seed = platform.index("Context->BackendImage.Objects", prepare)
        bind = platform.index("AppleAgxRenderSharedMemoryBindRelocationObjects(", prepare)
        relocate = platform.index("AppleAgxApplyRelocations(", bind)
        firmware = platform.index("AppleAgxFirmwareProviderInitialize(", relocate)
        self.assertLess(prepare, bind)
        self.assertLess(seed, bind)
        self.assertLess(bind, relocate)
        self.assertLess(relocate, firmware)
        self.assertIn("QueueImageReady", platform)

    def test_production_lifetime_uses_existing_external_image_provider(self):
        source = (RENDER / "src" / "backend_platform_windows.c").read_text()
        lifecycle = (RENDER / "src" / "lifecycle.c").read_text()
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()

        self.assertIn("AppleAgxPlatformProviderInitialize", source)
        self.assertIn("ProviderConfig.ExternalRender.BuildJob", source)
        self.assertIn("AdmissionMemoryRuntimeBorrowIo", source)
        self.assertIn("AdmissionMemoryRuntimeContextPublished", source)
        self.assertNotIn("CompleteUnavailable", source)
        self.assertNotIn("RetireUnavailable", source)
        self.assertIn("APPLE_AGX_PLATFORM_EXTERNAL_RENDER_ONLY=1", project)
        self.assertIn(r"src\backend_platform_windows.c", project)
        self.assertLess(lifecycle.index("AdmissionMemoryRuntimeStart(context)"),
                        lifecycle.index("AdmissionBackendImageStart(context)"))
        self.assertLess(lifecycle.index("AdmissionBackendImageStart(context)"),
                        lifecycle.index("AdmissionPlatformRuntimeStart(context)"))

    def test_completion_is_dual_event_driven_and_exact_fence_only(self):
        source = (RENDER / "src" / "backend_platform_windows.c").read_text()
        submit = (RENDER / "src" / "submission_windows.c").read_text()
        dispatch = (RENDER / "src" / "work_queue_windows.c").read_text()

        self.assertIn("AppleAgxPlatformProviderPoll", source)
        memory = (RENDER / "src" / "memory_runtime_windows.c").read_text()
        self.assertIn("APPLE_AGX_RENDER_TEMPLATE_FIXED_INPUT_FIRST_OBJECT", memory)
        self.assertIn("0x1100010000ULL", memory)
        # 985e80815 maps the fixed frame inputs with the native pipeline UAT attributes.
        self.assertIn("AppleAgxUatGpuPipelineShared", memory)
        self.assertIn("AppleAgxSchedulerActiveFence", source)
        self.assertIn("AppleAgxSchedulerCompleteActiveFence", source)
        self.assertIn("AdmissionRenderPacketComplete", source)
        self.assertIn("AdmissionBackendImageReleaseSubmission", source)
        self.assertIn("AppleAgxCompletionTransactionCanReport", source)
        self.assertIn("DXGK_INTERRUPT_DMA_COMPLETED", source)
        self.assertIn("AdmissionDispatchQueuedWork", submit)
        self.assertIn("AdmissionPlatformRuntimeSubmit", dispatch)
        self.assertNotIn("AdmissionSchedulerRecordCompletion(", source)

    def test_gdi_hardware_receipt_observes_existing_pipeline_only(self):
        platform = (RENDER / "src" / "backend_platform_windows.c").read_text()
        scheduler = (RENDER / "src" / "scheduler_windows.c").read_text()
        lifecycle = (RENDER / "src" / "lifecycle.c").read_text()
        project = (RENDER / "AppleAgxRenderAdmission.vcxproj").read_text()
        self.assertIn("AdmissionGdiReceiptBackendWindows", platform)
        self.assertIn("AdmissionGdiReceiptCompleteWindows", platform)
        self.assertLess(
            platform.index("DxgkCbSynchronizeExecution", platform.index("static APPLE_AGX_BACKEND_BOOL AdmissionBackendComplete")),
            platform.index("AdmissionGdiReceiptCompleteWindows", platform.index("static APPLE_AGX_BACKEND_BOOL AdmissionBackendComplete"))
        )
        self.assertIn("AdmissionGdiReceiptProgressWindows", platform)
        self.assertIn("failedProgress.Fence = description.Fence", platform)
        self.assertIn("(ULONG)runtime->Backend.Phase", platform)
        self.assertIn("AdmissionGdiReceiptDpcWindows", scheduler)
        self.assertIn("AdmissionPlatformRecordPostDpcHealth", scheduler)
        self.assertIn('L"Wom1PostDpcHealth"',
                      (RENDER / "src" / "gdi_receipt_windows.c").read_text())
        self.assertIn("AdmissionFlushGdiReceipt", lifecycle)
        self.assertIn(r"src\render_gdi_receipt.c", project)
        self.assertIn(r"src\gdi_receipt_windows.c", project)

    def test_submit_worker_does_not_persist_diagnostics_before_completion_poll(self):
        platform = (RENDER / "src" / "backend_platform_windows.c").read_text()
        worker = platform[platform.index("static VOID AdmissionPlatformWorker("):]
        submitted = worker.index("AppleAgxBackendRuntimeSubmit(")
        first_poll = worker.index("while (runtime->Backend.Phase ==", submitted)
        critical = worker[submitted:first_poll]
        receipts = (RENDER / "src" / "receipts.c").read_text()
        render_receipts = "".join(
            receipts[receipts.index("VOID " + name + "("):].split(
                "_Use_decl_annotations_", 1)[0]
            for name in (
                "AdmissionRecordVisibleAgx",
                "AdmissionRecordQueueSubmission",
                "AdmissionRecordQueueInfo",
                "AdmissionRecordBufferManager",
            )
        )
        correlation = (RENDER / "src" /
                       "render_call_correlation_windows.c").read_text()

        # Legacy per-submit evidence is exported but not made synchronously
        # durable on the render worker. The bounded correlation exporter owns
        # the only explicit flush and reports whether durability succeeded.
        self.assertNotIn("AdmissionRecordQueueSubmission(", critical)
        self.assertNotIn("AdmissionRecordQueueInfo(", critical)
        self.assertNotIn("AdmissionRecordBufferManager(", critical)
        after_poll = worker[first_poll:]
        self.assertIn("AdmissionRecordPreSubmitHeartbeat(", after_poll)
        self.assertIn("AdmissionRecordQueueSubmission(", after_poll)
        self.assertIn("AdmissionRecordQueueInfo(", after_poll)
        self.assertIn("AdmissionRecordBufferManager(", after_poll)
        self.assertNotIn("ZwFlushKey", render_receipts)
        self.assertIn("status = ZwFlushKey(key);", correlation)

    def test_bootstrap_profile_excludes_physical_agx_irq_routes(self):
        source = (RENDER / "src" / "backend_platform_windows.c").read_text()
        self.assertIn("memory_count == 5u", source)
        # IRQ-completion step 1: exactly one latched (synthetic scanout) line
        # and at most one level line (the ASC mailbox recv-not-empty route,
        # present only in the Mu AGX_MAILBOX_IRQ build); no GSIV literal.
        self.assertIn("edge_count == 1u", source)
        self.assertIn("level_count <= 1u", source)
        self.assertIn("CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE", source)
        self.assertIn(
            "J313_AGX_ABI_ADMISSION_SYNTHETIC_SCANOUT_GUEST_INTID", source)
        for irq in range(880, 889):
            self.assertNotIn(str(irq), source)

    def test_per_engine_tdr_waits_for_the_firmware_without_rtkit_stop(self):
        # G4-r3 (EXP1296): the retained firmware cannot be stopped and
        # restarted, so the reset proves quiescence by the job's own end.
        platform = (RENDER / "src" / "backend_platform_windows.c").read_text()
        scheduler = (RENDER / "src" / "scheduler_windows.c").read_text()

        self.assertIn("AdmissionPlatformRuntimeQuiesceActive", scheduler)
        self.assertIn("AdmissionPlatformRuntimeResponsive", scheduler)
        self.assertNotRegex(scheduler + platform, r"AdmissionPlatformRuntimeReset\(")
        quiesce = platform[platform.index(
            "NTSTATUS AdmissionPlatformRuntimeQuiesceActive("):platform.index(
            "BOOLEAN AdmissionPlatformRuntimeResponsive(")]
        for stop in ("AppleAgxRtkitSessionStop", "AppleAgxBackendRuntimeStop",
                     "AppleAgxPlatformProviderDestroy", "Queues.Stop"):
            self.assertNotIn(stop, quiesce)
        self.assertIn("AppleAgxPlatformProviderPoll", quiesce)
        active = scheduler[scheduler.index(
            "if (packetState == AdmissionRenderPacketActive)"):]
        self.assertNotIn("return STATUS_DEVICE_BUSY", active.split(
            "if (packetState == AdmissionRenderPacketQueued)")[0])

if __name__ == "__main__":
    unittest.main()
