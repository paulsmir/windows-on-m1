import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"


class WindowsPlatformProviderContractTest(unittest.TestCase):
    def test_provider_is_adapter_owned_and_default_path_is_fail_closed(self):
        header = (WINDOWS / "include" / "apple_agx_driver.h").read_text()
        source = (WINDOWS / "src" / "platform_provider_windows.c").read_text()

        self.assertIn("APPLE_AGX_PLATFORM_PROVIDER BackendPlatformProvider;", header)
        self.assertIn(
            "APPLE_AGX_PLATFORM_PROVIDER_CONFIG BackendPlatformProviderConfig;",
            header,
        )
        self.assertIn("BackendPlatformProviderConfigReady", header)
        self.assertIn("!Adapter->BackendPlatformProviderConfigReady", source)
        self.assertIn("return STATUS_NOT_SUPPORTED;", source)
        self.assertNotIn("STATUS_SUCCESS; /* placeholder", source)

    def test_provider_sources_are_part_of_the_windows_project(self):
        project = (WINDOWS / "AppleAgx.vcxproj").read_text()
        for name in (
            "platform_provider_windows.c",
            "apple_agx_event_allocator.c",
            "apple_agx_g13_queue_runtime.c",
            "apple_agx_g13_queue_provider.c",
            "apple_agx_platform_composer.c",
            "apple_agx_platform_provider.c",
            "apple_agx_render_shared_memory.c",
        ):
            self.assertIn(name, project)

    def test_new_provider_lifetime_inputs_fail_early(self):
        source = (WINDOWS / "src" / "platform_provider_windows.c").read_text()
        self.assertIn("Config->RenderSharedMemory == NULL", source)
        self.assertIn("Config->Transport.NowTicks == NULL", source)


if __name__ == "__main__":
    unittest.main()
