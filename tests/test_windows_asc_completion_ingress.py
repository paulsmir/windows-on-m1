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


if __name__ == "__main__":
    unittest.main()
