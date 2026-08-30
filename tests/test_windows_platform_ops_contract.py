import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"


class WindowsPlatformOpsContractTest(unittest.TestCase):
    def read(self, relative):
        return (WINDOWS / relative).read_text()

    def test_project_compiles_native_platform_ops(self):
        project = self.read("AppleAgx.vcxproj")
        self.assertIn(r"src\platform_ops_windows.c", project)

    def test_firmware_callbacks_map_to_existing_truthful_primitives(self):
        source = self.read("src/platform_ops_windows.c")
        for primitive in (
            "AppleAgxPowerSessionBegin",
            "AppleAgxPowerSessionEnd",
            "AppleAgxRtkitSessionBoot",
            "AppleAgxRtkitSessionStop",
            "AppleAgxRtkitStartEndpoint",
            "AppleAgxRtkitStopEndpoint",
            "AppleAgxRtkitInitdata",
            "AppleAgxDeviceControlPublishInitG13V13_5",
            "AppleAgxDeviceControlPublishUpdateIdleTimestampG13V13_5",
            "AppleAgxDeviceControlWaitForReceiptG13V13_5",
        ):
            self.assertIn(primitive, source)

    def test_doorbell_is_exact_and_quiesce_uses_exact_resumable_rtkit_stop(self):
        source = self.read("src/platform_ops_windows.c")
        self.assertIn("AppleAgxRtkitDoorbell", source)
        self.assertIn("J313_AGX_G2_DOORBELL_ENDPOINT", source)
        self.assertIn("APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL", source)
        quiesce = source[source.index("AppleAgxWindowsOwnerQuiesce("):]
        quiesce = quiesce[:quiesce.index("AppleAgxWindowsBuildPlatformOwnerConfig(")]
        for invariant in (
            "owner->QuiesceFence",
            "owner->QuiesceGeneration",
            "owner->Generation",
            "QueueProvider.PendingFence",
            "QueueProvider.Runtime.PendingFence",
            "AppleAgxRtkitSessionStop",
            "owner->Quiesced = TRUE",
        ):
            self.assertIn(invariant, quiesce)
        self.assertIn("KeGetCurrentIrql() != PASSIVE_LEVEL", quiesce)
        self.assertIn("~0ULL - J313_AGX_G2_STOP_TIMEOUT_MS", quiesce)
        self.assertNotIn("AppleAgxDeviceControlPublishDestroyContext", quiesce)
        self.assertNotIn("DxgkCbNotifyInterrupt", quiesce)

    def test_cache_sync_requires_exact_noncached_owned_object(self):
        source = self.read("src/platform_ops_windows.c")
        self.assertIn("AppleAgxWindowsMemoryObjectIsNonCached", source)
        self.assertIn("ChannelMemory.Objects[index]", source)
        self.assertIn("RenderSharedMemory.Objects[index]", source)
        self.assertIn("KeMemoryBarrier", source)

    def test_completed_power_transition_is_not_rejected_after_the_effect(self):
        source = self.read("src/platform_ops_windows.c")
        power_on = source[
            source.index("AppleAgxWindowsOwnerPowerOn("):
            source.index("AppleAgxWindowsOwnerPowerOff(")
        ]
        power_off = source[
            source.index("AppleAgxWindowsOwnerPowerOff("):
            source.index("AppleAgxWindowsOwnerBootAsc(")
        ]
        for callback in (power_on, power_off):
            self.assertIn("AppleAgxWindowsOwnerBeforeDeadline", callback)
            self.assertIn("return (unsigned char)NT_SUCCESS(status);", callback)
            self.assertEqual(callback.count("AppleAgxWindowsOwnerNowMs"), 0)

    def test_doorbell_deadline_addition_is_overflow_checked(self):
        source = self.read("src/platform_ops_windows.c")
        doorbell = source[
            source.index("AppleAgxWindowsOwnerRingDoorbell("):
            source.index("AppleAgxWindowsOwnerQuiesce(")
        ]
        self.assertIn("~0ULL - J313_AGX_G2_INITDATA_TIMEOUT_MS", doorbell)
        self.assertIn("return APPLE_AGX_BACKEND_FALSE;", doorbell)

    def test_stop_asc_reports_the_achieved_run_off_state(self):
        source = self.read("src/platform_ops_windows.c")
        stop = source[
            source.index("AppleAgxWindowsOwnerStopAsc("):
            source.index("AppleAgxWindowsOwnerEndpointValid(")
        ]
        self.assertIn("AppleAgxRtkitSessionStop", stop)
        self.assertIn("owner->RtkitSession.Running == APPLE_AGX_RTKIT_FALSE", stop)
        self.assertIn("result == AppleAgxRtkitSessionResultOk ||", stop)

    def test_power_state_predicates_are_revalidated_under_owner_mutex(self):
        source = self.read("src/platform_ops_windows.c")
        for begin, end, predicate in (
            ("AppleAgxWindowsOwnerPowerOn(", "AppleAgxWindowsOwnerPowerOff(",
             "owner->PowerSession.Base"),
            ("AppleAgxWindowsOwnerPowerOff(", "AppleAgxWindowsOwnerBootAsc(",
             "owner->PowerSession.Base"),
            ("AppleAgxWindowsOwnerBootAsc(", "AppleAgxWindowsOwnerStopAsc(",
             "owner->RtkitSession.Running"),
            ("AppleAgxWindowsOwnerStopAsc(", "AppleAgxWindowsOwnerEndpointValid(",
             "owner->RtkitSession.Running"),
        ):
            body = source[source.index(begin):source.index(end)]
            lock = body.index("ExAcquireFastMutex")
            self.assertGreater(body.rindex(predicate), lock)


if __name__ == "__main__":
    unittest.main()
