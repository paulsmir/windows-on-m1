import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"


class WindowsPlatformOwnerContractTest(unittest.TestCase):
    def read(self, relative):
        return (WINDOWS / relative).read_text()

    def test_project_compiles_adapter_lifetime_owner(self):
        project = self.read("AppleAgx.vcxproj")
        self.assertIn(r"src\platform_owner_windows.c", project)
        self.assertNotIn("APPLE_AGX_WINDOWS_PRODUCTION_BACKEND=1", project)

    def test_owner_has_explicit_stages_and_retained_provider_config(self):
        header = self.read("include/apple_agx_driver.h")
        owner = header[
            header.index("typedef struct _APPLE_AGX_WINDOWS_PLATFORM_OWNER"):
            header.index("} APPLE_AGX_WINDOWS_PLATFORM_OWNER;")
        ]
        self.assertIn("PDXGKRNL_INTERFACE Interface;", owner)
        self.assertIn("APPLE_AGX_PLATFORM_PROVIDER_CONFIG ProviderConfig;", owner)
        self.assertIn("APPLE_AGX_UAT_PUBLICATION_STATE FirmwareUatPublication;", owner)
        self.assertIn("APPLE_AGX_MEMORY_IO InitdataMemoryIo;", owner)
        self.assertIn("ULONG InitializedStages;", owner)
        self.assertIn("struct _APPLE_AGX_ADAPTER *Adapter;", owner)
        self.assertIn("ULONGLONG Generation;", owner)
        self.assertIn("ULONG QuiesceFence;", owner)
        self.assertIn("ULONGLONG QuiesceGeneration;", owner)
        self.assertIn("BOOLEAN Quiesced;", owner)
        for stage in (
            "AppleAgxPlatformOwnerStageSnapshot",
            "AppleAgxPlatformOwnerStageMmio",
            "AppleAgxPlatformOwnerStageHandoffMapped",
            "AppleAgxPlatformOwnerStageHandoffInitialized",
            "AppleAgxPlatformOwnerStageInitdata",
            "AppleAgxPlatformOwnerStageUatPublication",
            "AppleAgxPlatformOwnerStageRender",
            "AppleAgxPlatformOwnerStageTransport",
            "AppleAgxPlatformOwnerStageFirmware",
            "AppleAgxPlatformOwnerStageConfigured",
        ):
            self.assertIn(stage, header)

    def test_initialize_is_fail_closed_and_preserves_exact_pointer_identity(self):
        source = self.read("src/platform_owner_windows.c")
        self.assertIn("AppleAgxWindowsPlatformFirmwareOpsValid", source)
        self.assertIn("AppleAgxWindowsPlatformTransportOpsValid", source)
        self.assertIn("return STATUS_NOT_SUPPORTED;", source)
        for identity in (
            "&owner->Initdata.ChannelMemory",
            "&owner->FirmwareIo",
            "&owner->RenderIo",
            "&owner->RenderProvider",
            "&owner->Initdata.RenderSharedMemory",
            "&Adapter->BackendRuntime",
        ):
            self.assertIn(identity, source)
        self.assertIn("Config->Context == NULL", source)
        self.assertIn("Owner->FirmwarePrimitives.Context = Owner;", source)

    def test_cache_doorbell_and_quiesce_require_real_supplied_primitives(self):
        header = self.read("include/apple_agx_driver.h")
        transport = self.read("src/platform_transport_windows.c")
        self.assertIn("APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT_OPS Transport;", header)
        for callback in (
            "FlushForDevice",
            "FlushForCpu",
            "RingDoorbell",
            "Quiesce",
        ):
            self.assertIn(f"HardwareOps.{callback}", transport)
        self.assertIn("APPLE_AGX_DEVICE_CONTROL_DOORBELL_CHANNEL", transport)
        self.assertNotIn(
            "/* Requires the retained running RTKit endpoint owner. */",
            transport,
        )
        self.assertNotIn(
            "/* A pointer rebase is not proof that firmware stopped DMA. */",
            transport,
        )

    def test_handoff_uses_current_initialize_contract(self):
        source = self.read("src/platform_owner_windows.c")
        bind = source.index("AppleAgxGfxHandoffBindJ313(")
        initialize = source.index("AppleAgxGfxHandoffInitialize(")
        configured = source.index("AppleAgxPlatformOwnerStageConfigured")
        self.assertLess(bind, initialize)
        self.assertLess(initialize, configured)
        self.assertIn("J313_AGX_G2_HANDOFF_SIZE", source)
        self.assertIn("DxgkCbMapMemory", source)
        self.assertIn("DxgkCbUnmapMemory", source)

    def test_firmware_boundary_masks_initdata_to_44_bits(self):
        source = self.read("src/platform_owner_windows.c")
        self.assertIn("APPLE_AGX_FIRMWARE_INITDATA_ADDRESS_MASK", source)
        self.assertIn("(1ULL << 44u) - 1ULL", source)
        self.assertIn(
            "owner->Initdata.InitdataVirtualAddress &\n"
            "      APPLE_AGX_FIRMWARE_INITDATA_ADDRESS_MASK",
            source,
        )

    def test_destroy_is_retry_safe_and_does_not_clear_after_failed_release(self):
        source = self.read("src/platform_owner_windows.c")
        destroy = source[source.index("AppleAgxWindowsPlatformOwnerDestroy("):]
        clear = destroy.rindex("RtlZeroMemory(owner, sizeof(*owner));")
        self.assertIn("Adapter->BackendRuntimeStarted", destroy)
        self.assertIn("AppleAgxBackendRuntimeStopped", destroy)
        self.assertLess(destroy.index("Adapter->BackendRuntimeStarted"), clear)
        for release in (
            "AppleAgxWindowsBackendReleasePlatformIo",
            "AppleAgxFirmwareProviderDestroy",
            "AppleAgxRtkitSessionStop",
            "AppleAgxPowerSessionEnd",
            "AppleAgxReleaseMmioMapping",
            "AppleAgxInitdataMemoryDestroy",
        ):
            self.assertIn(release, destroy)
            self.assertLess(destroy.index(release), clear)
        self.assertGreaterEqual(destroy[:clear].count("return "), 6)

    def test_configured_stage_means_backend_accepted_exact_owner_config(self):
        source = self.read("src/platform_owner_windows.c")
        build = source.index("owner->ProviderConfig.ChannelMemory")
        admit = source.index("AppleAgxWindowsBackendConfigurePlatformProvider(")
        configured = source.index(
            "owner->InitializedStages |= AppleAgxPlatformOwnerStageConfigured"
        )
        self.assertLess(build, admit)
        self.assertLess(admit, configured)
        self.assertIn("Adapter, &owner->ProviderConfig", source[admit:configured])
        self.assertIn(
            "AppleAgxWindowsPlatformOwnerUnwind(Adapter, status)",
            source[admit:configured],
        )

    def test_destroy_releases_backend_config_before_erasing_owner(self):
        source = self.read("src/platform_owner_windows.c")
        destroy = source[source.index("AppleAgxWindowsPlatformOwnerDestroy("):]
        release = destroy.index("AppleAgxWindowsBackendReleasePlatformIo(Adapter)")
        clear = destroy.rindex("RtlZeroMemory(owner, sizeof(*owner));")
        self.assertLess(release, clear)
        self.assertNotIn("AppleAgxPlatformProviderDestroy(", destroy[:clear])

    def test_adapter_start_builds_and_initializes_owner_before_backend(self):
        source = self.read("src/adapter.c")
        production = source[
            source.index("AppleAgxSubmissionResourcesInitialize("):
            source.index("AppleAgxRecordStartDeviceBoundary(",
                         source.index("AppleAgxWindowsBackendStart("))
        ]
        build = production.index("AppleAgxWindowsBuildPlatformOwnerConfig(")
        initialize = production.index("AppleAgxWindowsPlatformOwnerInitialize(")
        backend = production.index("AppleAgxWindowsBackendStart(")
        self.assertLess(build, initialize)
        self.assertLess(initialize, backend)

    def test_adapter_teardown_is_strict_reverse_and_fail_closed(self):
        source = self.read("src/adapter.c")
        for begin, end in (
            ("AppleAgxDdiStopDevice(", "AppleAgxDdiRemoveDevice("),
            ("AppleAgxDdiRemoveDevice(", "AppleAgxDdiDispatchIoRequest("),
        ):
            body = source[source.index(begin):source.index(end)]
            backend = body.index("AppleAgxWindowsBackendStop(adapter)")
            owner = body.index("AppleAgxWindowsPlatformOwnerDestroy(adapter)")
            gdi = body.index("AppleAgxWindowsGdiMemoryPoolDestroy(adapter)")
            submission = body.index("AppleAgxSubmissionResourcesDestroy(adapter)")
            self.assertLess(backend, owner)
            self.assertLess(owner, gdi)
            self.assertLess(gdi, submission)
            between_backend_and_owner = body[backend:owner]
            between_owner_and_gdi = body[owner:gdi]
            self.assertIn("return cleanupStatus;", between_backend_and_owner)
            self.assertIn("return cleanupStatus;", between_owner_and_gdi)


if __name__ == "__main__":
    unittest.main()
