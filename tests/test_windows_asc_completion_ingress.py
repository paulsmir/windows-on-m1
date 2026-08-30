import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"


class WindowsAscCompletionIngressTest(unittest.TestCase):
    def read(self, relative):
        return (WINDOWS / relative).read_text()

    def test_isr_drains_only_nonblocking_asc_transport_and_queues_dpc(self):
        source = self.read("src/adapter.c")
        isr = source[
            source.index("AppleAgxDdiInterruptRoutine("):
            source.index("AppleAgxDdiDpcRoutine(")
        ]
        self.assertIn("AppleAgxAscIrqInboxDrainSynchronized", isr)
        self.assertIn("APPLE_AGX_ASC_IRQ_DRAIN_BUDGET", isr)
        self.assertIn("DxgkCbQueueDpc", isr)
        self.assertIn("MessageNumber != 0u", isr)
        self.assertNotIn("AppleAgxPlatformProviderPoll", isr)
        self.assertNotIn("DxgkCbNotifyInterrupt", isr)

    def test_dpc_separates_firmware_wake_from_dxgkrnl_notification(self):
        source = self.read("src/adapter.c")
        dpc = source[source.index("AppleAgxDdiDpcRoutine("):]
        self.assertIn("AscWakeDpcPending", dpc)
        self.assertIn("DxgkNotifyDpcPending", dpc)
        self.assertIn("AppleAgxScheduleSubmissionWorkerForFirmwareWake", dpc)
        self.assertIn("DxgkCbNotifyDpc", dpc)

    def test_passive_worker_pops_under_interrupt_synchronization_and_polls(self):
        source = self.read("src/scheduler_windows.c")
        self.assertIn("AppleAgxPopAscInboxAtInterrupt", source)
        self.assertIn("DxgkCbSynchronizeExecution", source)
        self.assertIn("AppleAgxPlatformProviderPoll", source)
        self.assertIn("AppleAgxAscIrqMessageIsEventWake", source)
        self.assertIn("APPLE_AGX_PLATFORM_EVENT_POLL_BUDGET", source)

    def test_wddm_notify_path_sets_its_own_dpc_reason(self):
        source = self.read("src/scheduler_windows.c")
        self.assertIn("DxgkNotifyDpcPending", source)
        self.assertIn("DxgkCbNotifyInterrupt", source)
        self.assertIn("DxgkCbQueueDpc", source)

    def test_irq_close_failure_restores_retryable_ingress_ownership(self):
        source = self.read("src/adapter.c")
        close = source[
            source.index("AppleAgxCloseAscIrqIngress("):
            source.index("_Use_decl_annotations_ NTSTATUS AppleAgxDdiAddDevice(")
        ]
        self.assertIn(
            "InterlockedExchange(&Adapter->AscIrqEnabled, irqWasEnabled)",
            close,
        )
        self.assertIn(
            "InterlockedExchange(&Adapter->DpcIngressEnabled, dpcWasEnabled)",
            close,
        )
        self.assertIn("if (!NT_SUCCESS(status) || !closed)", close)
        self.assertLess(
            close.index("if (!NT_SUCCESS(status) || !closed)"),
            close.index("InterlockedExchange(&Adapter->AscWakeDpcPending, 0)"),
        )

    def test_teardown_disables_and_flushes_queued_dpcs_before_owner_release(self):
        source = self.read("src/adapter.c")
        close = source[
            source.index("AppleAgxCloseAscIrqIngress("):
            source.index("_Use_decl_annotations_ NTSTATUS AppleAgxDdiAddDevice(")
        ]
        stop = source[
            source.index("AppleAgxDdiStopDevice("):
            source.index("AppleAgxDdiRemoveDevice(")
        ]
        dpc = source[source.index("AppleAgxDdiDpcRoutine("):]
        self.assertIn("DpcIngressEnabled", close)
        self.assertIn("KeFlushQueuedDpcs()", close)
        self.assertIn("DpcIngressEnabled", dpc)
        self.assertLess(
            stop.index("AppleAgxSubmissionAdmissionStop(adapter)"),
            stop.index("AppleAgxCloseAscIrqIngress(adapter)"),
        )
        self.assertLess(
            stop.index("AppleAgxCloseAscIrqIngress(adapter)"),
            stop.index("AppleAgxWindowsBackendStop(adapter)"),
        )
        backend_stop = stop.index("AppleAgxWindowsBackendStop(adapter)")
        post_stop_flush = stop.index("KeFlushQueuedDpcs()", backend_stop)
        self.assertLess(backend_stop, post_stop_flush)
        self.assertLess(
            post_stop_flush,
            stop.index("AppleAgxWindowsPlatformOwnerDestroy(adapter)"),
        )

    def test_closed_asc_ingress_does_not_drop_pending_dxgkrnl_notify_dpc(self):
        source = self.read("src/adapter.c")
        close = source[
            source.index("AppleAgxCloseAscIrqIngress("):
            source.index("_Use_decl_annotations_ NTSTATUS AppleAgxDdiAddDevice(")
        ]
        dpc = source[source.index("AppleAgxDdiDpcRoutine("):]
        initial_guard = dpc[:dpc.index("#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)")]
        firmware_branch = dpc[
            dpc.index("#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)"):
            dpc.index("#endif", dpc.index("#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)"))
        ]

        self.assertNotIn("DpcIngressEnabled", initial_guard)
        self.assertIn("DpcIngressEnabled", firmware_branch)
        self.assertNotIn("DxgkNotifyDpcPending, 0", close)
        self.assertIn("DxgkCbNotifyDpc", dpc)


if __name__ == "__main__":
    unittest.main()
