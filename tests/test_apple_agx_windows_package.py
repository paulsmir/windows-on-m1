from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
WINDOWS = ROOT / "drivers" / "apple-agx" / "windows"
WORKFLOW = ROOT / ".github" / "workflows" / "apple-agx-wdk.yml"


class AppleAgxWindowsPackageTests(unittest.TestCase):
    def read(self, relative):
        return (WINDOWS / relative).read_text()

    def test_production_backend_is_explicit_opt_in_build_contract(self):
        project = self.read("AppleAgx.vcxproj")
        script = self.read("scripts/build-driver.ps1")
        self.assertIn("<AppleAgxProductionBackend", project)
        self.assertIn("'$(AppleAgxProductionBackend)'=='true'", project)
        self.assertIn("APPLE_AGX_WINDOWS_PRODUCTION_BACKEND", project)
        self.assertIn("[switch]$ProductionBackend", script)
        self.assertIn("AppleAgxProductionBackend=$productionBackendValue", script)
        self.assertIn("ProductionBackend cannot be combined", script)
        self.assertNotIn(
            "<AppleAgxProductionBackend>true</AppleAgxProductionBackend>",
            project,
        )

    def test_production_project_links_the_event_allocator(self):
        project = self.read("AppleAgx.vcxproj")
        self.assertIn(
            r'..\shared\src\apple_agx_event_allocator.c',
            project,
        )
        self.assertIn(
            r'..\shared\include\apple_agx_event_allocator.h',
            project,
        )
        self.assertIn(
            r'..\shared\include\apple_agx_exp208_relocation.h',
            project,
        )
        self.assertIn(
            r'..\shared\src\apple_agx_asc_irq_inbox.c',
            project,
        )
        self.assertIn(
            r'..\shared\include\apple_agx_asc_irq_inbox.h',
            project,
        )
        self.assertIn(
            r'..\shared\src\apple_agx_exp208_dynamic.c',
            project,
        )
        self.assertIn(
            r'..\shared\include\apple_agx_exp208_dynamic.h',
            project,
        )

    def test_package_binds_only_to_the_opt_in_acpi_device(self):
        inf = self.read("AppleAgx.inf")
        self.assertIn("Class=Display", inf)
        self.assertIn("ClassGuid={4d36e968-e325-11ce-bfc1-08002be10318}",
                      inf)
        self.assertIn("ACPI\\APPL0002", inf)
        self.assertNotIn("PCI\\CC_03", inf)
        self.assertIn("CatalogFile=AppleAgx.cat", inf)

    def test_driver_uses_the_last_hardware_admitted_wddm_contract(self):
        driver = self.read("src/driver.c")
        self.assertIn("DRIVER_INITIALIZATION_DATA", driver)
        self.assertIn("DxgkInitialize(", driver)
        self.assertNotIn("DxgkInitializeDisplayOnlyDriver", driver)
        self.assertIn(
            "initialization.Version = DXGKDDI_INTERFACE_VERSION_WDDM3_0",
            driver,
        )
        self.assertNotIn(
            "initialization.Version = DXGKDDI_INTERFACE_VERSION_WDDM2_6",
            driver,
        )
        self.assertRegex(driver, r"status\s*=\s*DxgkInitialize\(")
        self.assertRegex(driver, r"return\s+status\s*;")

    def test_driver_compile_and_runtime_wddm_abi_cannot_diverge(self):
        driver = self.read("src/driver.c")
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")

        self.assertIn(
            "DXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM3_0",
            project,
        )
        self.assertNotIn("AppleAgxWddm26AbiQualification", project)
        self.assertNotIn("AppleAgxDdiInterfaceVersion", project)
        self.assertNotIn("Wddm26AbiQualification", build)
        self.assertIn(
            "C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 1296)",
            driver,
        )
        self.assertIn('<ClCompile Include="src\\memory_windows.c"', project)

    def test_vidmm_aperture_paging_is_real_and_advertised_only_when_ready(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        paging_path = WINDOWS / "src" / "paging_windows.c"
        fail_closed = self.read("src/fail_closed.c")
        segment = self.read("src/segment_windows.c")

        self.assertTrue(paging_path.exists())
        paging = paging_path.read_text()
        self.assertIn(
            '<ClCompile Include="src\\paging_windows.c" '
            'Condition="\'$(AppleAgxLifecycleQualification)\'!=\'true\'" />',
            project,
        )
        self.assertIn("#ifdef APPLE_AGX_G2_LIFECYCLE_QUALIFICATION", fail_closed)
        self.assertIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT", paging)
        self.assertNotIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT2", paging)
        self.assertIn("DXGK_OPERATION_UNMAP_APERTURE_SEGMENT", paging)
        self.assertIn("AppleAgxCopyMdlPhysicalPages", paging)
        self.assertIn("AppleAgxSoftwareApertureMap", paging)
        self.assertIn("AppleAgxSoftwareApertureUnmap", paging)
        self.assertNotIn("AppleAgxUatMapBatch", paging)
        self.assertNotIn("AppleAgxUatReplaceBatch", paging)
        self.assertIn("#define APPLE_AGX_GDI_APERTURE_SEGMENT_ID 1u", header)
        self.assertIn("output->PagingBufferSegmentId =", segment)
        self.assertIn("topology.PagingBufferSegmentId", segment)
        self.assertIn("SupportKernelModeCommandBuffer = 0", self.read("src/adapter.c"))

    def test_physical_engine_vidmm_contract_has_software_aperture_and_local_memory(self):
        header = self.read("include/apple_agx_driver.h")
        adapter = self.read("src/adapter.c")
        segment = self.read("src/segment_windows.c")
        gdi = self.read("src/gdi_windows.c")
        paging = self.read("src/paging_windows.c")
        memory = self.read("src/memory_windows.c")

        # Segment 1 is a CPU-side 4-KiB PFN aperture.  Segment 2 is the
        # physically linear 64-KiB local pool permanently mapped by AGX UAT.
        self.assertIn("#define APPLE_AGX_GDI_SEGMENT_COUNT 2u", header)
        self.assertIn("#define APPLE_AGX_GDI_APERTURE_SEGMENT_ID 1u", header)
        self.assertIn("#define APPLE_AGX_GDI_LOCAL_SEGMENT_ID 2u", header)
        self.assertIn("AppleAgxPhysicalTopologyDescribe", segment)
        self.assertIn("Flags.PopulatedFromSystemMemory", segment)

        # Logical ADLs and MapApertureSegment2 are a separate IOMMU contract.
        # Until that contract exists, use the physical-MDL operation and keep
        # the capability bit truthfully clear.
        self.assertIn("MapAperture2Supported = 0", adapter)
        self.assertIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT", paging)
        self.assertNotIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT2", paging)
        self.assertIn("AppleAgxCopyMdlPhysicalPages", paging)
        self.assertIn("MmGetMdlPfnArray", paging)
        self.assertNotIn("AppleAgxWindowsTranslateMdlPages", paging)

        # Render allocations reside only in the fixed local segment; the
        # aperture remains paging-only and eviction is implicit system memory.
        self.assertIn(
            "SupportedReadSegmentSet = APPLE_AGX_GDI_LOCAL_SEGMENT_SET",
            gdi,
        )
        self.assertIn(
            "SupportedWriteSegmentSet = APPLE_AGX_GDI_LOCAL_SEGMENT_SET",
            gdi,
        )
        self.assertIn("EvictionSegmentSet = 0", gdi)

    def test_vidmm_paging_owns_bounded_software_aperture(self):
        header = self.read("include/apple_agx_driver.h")
        segment = self.read("src/segment_windows.c")
        paging = self.read("src/paging_windows.c")

        self.assertIn("APPLE_AGX_SOFTWARE_APERTURE_PAGE_COUNT", header)
        self.assertIn("*SoftwareApertureEntries", header)
        self.assertIn("AppleAgxWindowsPagingInitialize(Adapter)", segment)
        self.assertIn("AppleAgxWindowsPagingDestroy(Adapter)", segment)
        self.assertIn("AppleAgxSoftwareApertureInitialize", paging)
        self.assertIn("ExAllocatePool2", paging)
        self.assertIn("UnmapApertureSegment.DummyPage", paging)
        self.assertNotIn("ApertureDummyPage", paging)
        self.assertIn("PagingReady = TRUE", paging)

    def test_driver_entry_is_declared_before_init_section_pragma(self):
        driver = self.read("src/driver.c")
        declaration = driver.index("DRIVER_INITIALIZE DriverEntry;")
        pragma = driver.index("#pragma alloc_text(INIT, DriverEntry)")
        self.assertLess(declaration, pragma)

    def test_power_qualification_persists_driver_entry_boundary(self):
        driver = self.read("src/driver.c")
        diagnostics_path = WINDOWS / "src" / "driver_diagnostics.c"
        project = self.read("AppleAgx.vcxproj")

        self.assertTrue(diagnostics_path.exists())
        diagnostics = diagnostics_path.read_text()
        self.assertIn("AppleAgxRecordDriverEntryBoundary", diagnostics)
        self.assertIn("ZwOpenKey", diagnostics)
        self.assertIn("ZwSetValueKey", diagnostics)
        self.assertIn("Wom1DriverEntryStage", diagnostics)
        self.assertIn("Wom1DxgkInitializeStatus", diagnostics)
        self.assertIn("#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", driver)
        self.assertIn("AppleAgxRecordDriverEntryBoundary", driver)
        self.assertRegex(driver, r"status\s*=\s*DxgkInitialize\(")
        self.assertRegex(driver, r"return\s+status\s*;")
        self.assertIn("src\\driver_diagnostics.c", project)

    def test_power_qualification_persists_device_lifecycle_boundaries(self):
        diagnostics = self.read("src/driver_diagnostics.c")

        self.assertIn("IoOpenDeviceRegistryKey", diagnostics)
        self.assertIn("PLUGPLAY_REGKEY_DEVICE", diagnostics)
        self.assertIn("KEY_SET_VALUE", diagnostics)
        self.assertIn("Wom1AddDeviceStage", diagnostics)
        self.assertIn("Wom1AddDeviceStatus", diagnostics)
        self.assertIn("Wom1StartDeviceStage", diagnostics)
        self.assertIn("Wom1StartDeviceStatus", diagnostics)
        self.assertIn("AppleAgxRecordAddDeviceBoundary", diagnostics)
        self.assertIn("AppleAgxRecordStartDeviceBoundary", diagnostics)
        self.assertIn("AppleAgxLogStartStage", diagnostics)
        self.assertIn("#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", diagnostics)
        self.assertNotIn("MmMapIoSpace", diagnostics)
        self.assertNotIn("WRITE_REGISTER", diagnostics)

    def test_add_and_start_callbacks_publish_the_persistent_boundary(self):
        adapter = self.read("src/adapter.c")

        self.assertGreaterEqual(
            adapter.count("AppleAgxRecordAddDeviceBoundary"), 3
        )
        self.assertGreaterEqual(
            adapter.count("AppleAgxRecordStartDeviceBoundary"), 7
        )
        self.assertNotIn("AppleAgxLogStartStage", adapter)
        self.assertIn("AppleAgxAddEntered", adapter)
        self.assertIn("AppleAgxAddReturned", adapter)
        for stage in (
            "AppleAgxStartEntered",
            "AppleAgxStartDeviceInformation",
            "AppleAgxStartResourcesValidated",
            "AppleAgxStartStateValidated",
            "AppleAgxStartBrokerAddress",
            "AppleAgxStartBrokerTransaction",
            "AppleAgxStartFailClosed",
        ):
            self.assertIn(stage, adapter)

    def test_power_qualification_persists_bounded_translated_descriptors(self):
        adapter = self.read("src/adapter.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("AppleAgxRecordTranslatedResources", header)
        self.assertIn("AppleAgxRecordTranslatedResources", diagnostics)
        self.assertIn("APPLE_AGX_DIAGNOSTIC_RESOURCE_LIMIT 16", diagnostics)
        self.assertIn("Wom1ResourceFullCount", diagnostics)
        self.assertIn("Wom1ResourceDescriptorCount", diagnostics)
        self.assertIn("Wom1ResourceOverflow", diagnostics)
        for suffix in (
            "Type", "Share", "Flags", "StartLow", "StartHigh", "Length",
            "Level", "Vector", "AffinityLow", "AffinityHigh",
        ):
            self.assertIn(f'L"Wom1Resource%02lu{suffix}"', diagnostics)
        self.assertIn("#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", diagnostics)
        self.assertNotIn("MmMapIoSpace", diagnostics)
        self.assertNotIn("WRITE_REGISTER", diagnostics)

        record = adapter.index("AppleAgxRecordTranslatedResources")
        validate = adapter.index("AppleAgxValidateTranslatedResources")
        self.assertLess(record, validate)
        qualification_guard = adapter.rfind(
            "#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", 0, record
        )
        self.assertGreaterEqual(qualification_guard, 0)
        self.assertLess(record, adapter.index("#endif", qualification_guard))

    def test_wdk_display_headers_follow_required_base_type_order(self):
        header = self.read("include/apple_agx_driver.h")
        ordered = (
            "#include <ntddk.h>",
            "#include <windef.h>",
            "#include <winerror.h>",
            "#include <wingdi.h>",
            "#include <ntddvdeo.h>",
            "#include <d3dkmddi.h>",
            "#include <d3dkmthk.h>",
            "#include <dispmprt.h>",
        )
        positions = [header.index(include) for include in ordered]
        self.assertEqual(positions, sorted(positions))

    def test_full_kmd_registers_fail_closed_render_only_contract(self):
        driver = self.read("src/driver.c")
        required = (
            "DxgkDdiAddDevice", "DxgkDdiStartDevice", "DxgkDdiStopDevice",
            "DxgkDdiRemoveDevice", "DxgkDdiDispatchIoRequest",
            "DxgkDdiInterruptRoutine", "DxgkDdiDpcRoutine",
            "DxgkDdiQueryChildRelations", "DxgkDdiQueryChildStatus",
            "DxgkDdiQueryDeviceDescriptor", "DxgkDdiSetPowerState",
            "DxgkDdiResetDevice", "DxgkDdiUnload",
            "DxgkDdiQueryAdapterInfo", "DxgkDdiNotifyAcpiEvent",
            "DxgkDdiQueryInterface", "DxgkDdiControlEtwLogging",
            "DxgkDdiCreateDevice", "DxgkDdiDestroyDevice",
            "DxgkDdiCreateAllocation", "DxgkDdiDestroyAllocation",
            "DxgkDdiDescribeAllocation",
            "DxgkDdiGetStandardAllocationDriverData",
            "DxgkDdiOpenAllocation", "DxgkDdiCloseAllocation",
            "DxgkDdiPatch", "DxgkDdiSubmitCommand",
            "DxgkDdiBuildPagingBuffer", "DxgkDdiPreemptCommand",
            "DxgkDdiRender", "DxgkDdiPresent",
            "DxgkDdiResetFromTimeout", "DxgkDdiRestartFromTimeout",
            "DxgkDdiEscape", "DxgkDdiCollectDbgInfo",
            "DxgkDdiQueryCurrentFence", "DxgkDdiControlInterrupt",
            "DxgkDdiCreateContext", "DxgkDdiDestroyContext",
            "DxgkDdiRenderKm", "DxgkDdiQueryDependentEngineGroup",
            "DxgkDdiQueryEngineStatus", "DxgkDdiResetEngine",
            "DxgkDdiCancelCommand", "DxgkDdiSetPowerComponentFState",
            "DxgkDdiPowerRuntimeControlRequest", "DxgkDdiGetNodeMetadata",
            "DxgkDdiCreateProcess",
            "DxgkDdiDestroyProcess", "DxgkDdiCalibrateGpuClock",
            "DxgkDdiSetStablePowerState",
        )
        for callback in required:
            self.assertRegex(driver, rf"initialization\.{callback}\s*=")

        forbidden = (
            "DxgkDdiPresentDisplayOnly",
            "DxgkDdiSubmitCommandVirtual",
        )
        for callback in forbidden:
            self.assertNotRegex(driver, rf"initialization\.{callback}\s*=")

    def test_device_and_context_lifecycle_is_real_and_hardware_inert(self):
        project = self.read("AppleAgx.vcxproj")
        lifecycle_path = WINDOWS / "src/device_context_windows.c"
        self.assertTrue(lifecycle_path.exists())
        lifecycle = lifecycle_path.read_text()
        fail_closed = self.read("src/fail_closed.c")

        self.assertIn('<ClCompile Include="src\\device_context_windows.c" />', project)
        for callback in (
            "AppleAgxDdiCreateDevice",
            "AppleAgxDdiDestroyDevice",
            "AppleAgxDdiCreateContext",
            "AppleAgxDdiDestroyContext",
        ):
            self.assertIn(callback, lifecycle)
            self.assertNotIn(callback, fail_closed)

        self.assertIn("RuntimeDevice = CreateDevice->hDevice", lifecycle)
        self.assertIn("RuntimeContext = CreateContext->hContext", lifecycle)
        self.assertIn("AppleAgxSchedulerCreateContext", lifecycle)
        self.assertIn("AppleAgxSchedulerDestroyContext", lifecycle)
        self.assertIn("CreateDevice->hDevice = device", lifecycle)
        self.assertIn("CreateContext->hContext = context", lifecycle)
        self.assertIn("ContextInfo.DmaBufferSegmentSet = 0", lifecycle)
        self.assertIn("CreateContext->Flags.GdiContext", lifecycle)
        self.assertIn("APPLE_AGX_GDI_ALLOCATION_LIST_SIZE", lifecycle)
        self.assertIn("APPLE_AGX_GDI_PATCH_LIST_SIZE", lifecycle)
        for unsafe in (
            "WRITE_REGISTER", "MmMapIoSpace", "DxgkCbMapMemory",
            "DxgkCbNotifyInterrupt", "DxgkCbSynchronizeExecution",
        ):
            self.assertNotIn(unsafe, lifecycle)

    def test_full_kmd_answers_the_pre_start_wddm_device_caps_query(self):
        adapter = self.read("src/adapter.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        header = self.read("include/apple_agx_driver.h")

        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]
        self.assertIn("DXGKQAITYPE_WDDMDEVICECAPS", query)
        self.assertIn("sizeof(DXGK_WDDMDEVICECAPS)", query)
        self.assertIn("DXGKDDI_WDDMv3_0", query)
        self.assertIn("AppleAgxRecordQueryAdapterInfoBoundary", query)
        self.assertIn("Wom1QueryAdapterInfoType", diagnostics)
        self.assertIn("Wom1QueryAdapterInfoStatus", diagnostics)
        self.assertIn("AppleAgxRecordQueryAdapterInfoBoundary", header)

        # EXP199 changes only the earlier pre-StartDevice gate.  StartDevice
        # must remain fail-closed so the hardware run discriminates the two
        # lifecycle boundaries without touching AGX hardware.
        self.assertIn("AppleAgxStartFailClosed", adapter)
        self.assertIn("return STATUS_NOT_SUPPORTED;", adapter)

    def test_full_graphics_caps_do_not_advertise_unimplemented_preemption(self):
        adapter = self.read("src/adapter.c")
        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]

        self.assertIn("DXGKQAITYPE_DRIVERCAPS", query)
        self.assertIn("sizeof(DXGK_DRIVERCAPS)", query)
        self.assertIn("RtlZeroMemory(caps, sizeof(*caps));", query)
        self.assertIn("caps->HighestAcceptableAddress.QuadPart = -1;", query)

        driver_caps = query.index("DXGKQAITYPE_DRIVERCAPS")
        next_case = query.index("DXGKQAITYPE_WDDMDEVICECAPS", driver_caps)
        driver_caps_reply = query[driver_caps:next_case]
        self.assertIn("caps->WDDMVersion = 0;", driver_caps_reply)
        self.assertIn(
            "caps->SchedulingCaps.PreemptionAware = 0;", driver_caps_reply
        )
        self.assertIn(
            "caps->PreemptionCaps.GraphicsPreemptionGranularity =\n"
            "          D3DKMDT_GRAPHICS_PREEMPTION_NONE;",
            driver_caps_reply,
        )
        self.assertIn(
            "caps->PreemptionCaps.ComputePreemptionGranularity =\n"
            "          D3DKMDT_COMPUTE_PREEMPTION_NONE;",
            driver_caps_reply,
        )
        self.assertIn(
            "caps->FlipCaps.FlipOnVSyncMmIo = TRUE;", driver_caps_reply
        )

    def test_render_only_mmio_flip_contract_has_a_truthful_present_ddi(self):
        driver = self.read("src/driver.c")
        fail_closed = self.read("src/fail_closed.c")

        self.assertIn(
            "initialization.DxgkDdiPresent = AppleAgxDdiPresent;", driver
        )
        self.assertNotIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiPresent", fail_closed
        )
        self.assertIn(
            "Present->pDmaBuffer != NULL", fail_closed
        )
        self.assertIn("return STATUS_SUCCESS;", fail_closed)

    def test_gdi_contract_core_is_compiled_but_not_advertised_early(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"..\shared\src\apple_agx_gdi.c", project)
        self.assertIn(r"..\shared\include\apple_agx_gdi.h", project)

        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]
        driver_caps = query.index("DXGKQAITYPE_DRIVERCAPS")
        next_case = query.index("DXGKQAITYPE_WDDMDEVICECAPS", driver_caps)
        caps = query[driver_caps:next_case]
        self.assertIn("SupportKernelModeCommandBuffer = 0", caps)
        self.assertIn(
            "caps->MemoryManagementCaps.MapAperture2Supported = 0;",
            caps,
        )

    def test_windows_memory_never_treats_guest_pfns_as_apple_physical_addresses(self):
        project = self.read("AppleAgx.vcxproj")
        memory = self.read("src/memory_windows.c")

        self.assertIn(r"..\..\..\m1n1_windows\src", project)
        self.assertIn("hv_guest_ipa_pa.h", memory)
        self.assertIn("__hvc(HV_GUEST_IPA_PA_HVC_IMMEDIATE", memory)
        self.assertIn("HV_GUEST_IPA_PA_STATUS_SUCCESS", memory)
        self.assertNotIn("*DeviceBase = basePage * PAGE_SIZE;", memory)

    def test_windows_adl_translation_handles_both_documented_layouts(self):
        memory = self.read("src/memory_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("AppleAgxWindowsBindTranslationScratch", header)
        self.assertIn("AppleAgxWindowsTranslateAdlPages", header)
        self.assertIn("Adl->Flags.Contiguous", memory)
        self.assertIn("Adl->BasePageNumber", memory)
        self.assertIn("Adl->Pages[AdlOffset + index + translated]", memory)
        self.assertIn("HV_GUEST_IPA_PA_MAX_PAGES", memory)
        self.assertIn("ExAcquireFastMutex", memory)
        self.assertIn("ExReleaseFastMutex", memory)

    def test_gdi_standard_allocation_is_real_but_capability_stays_clear(self):
        project = self.read("AppleAgx.vcxproj")
        gdi = self.read("src/gdi_windows.c")
        fail_closed = self.read("src/fail_closed.c")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"src\gdi_windows.c", project)
        self.assertIn("D3DKMDT_STANDARDALLOCATION_GDISURFACE", gdi)
        self.assertIn("D3DKMDT_GDISURFACE_STAGING_CPUVISIBLE", gdi)
        self.assertIn("D3DKMDT_GDISURFACE_EXISTINGSYSMEM", gdi)
        self.assertIn("D3DDDIFMT_A8", gdi)
        self.assertIn("AppleAgxGdiDescribeSurface", gdi)
        self.assertIn("AllocationPrivateDriverDataSize", gdi)
        self.assertNotIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiGetStandardAllocationDriverData",
            fail_closed,
        )

        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]
        driver_caps = query.index("DXGKQAITYPE_DRIVERCAPS")
        next_case = query.index("DXGKQAITYPE_WDDMDEVICECAPS", driver_caps)
        caps = query[driver_caps:next_case]
        self.assertIn("SupportKernelModeCommandBuffer", caps)

    def test_gdi_allocation_lifecycle_is_real_but_memory_gated(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        gdi = self.read("src/gdi_windows.c")
        fail_closed = self.read("src/fail_closed.c")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"src\gdi_windows.c", project)
        self.assertIn("APPLE_AGX_GDI_ALLOCATION", header)
        self.assertIn("APPLE_AGX_GDI_ALLOCATION_MAGIC", header)
        for entrypoint in (
            "AppleAgxDdiCreateAllocation",
            "AppleAgxDdiDestroyAllocation",
            "AppleAgxDdiDescribeAllocation",
        ):
            self.assertIn(entrypoint, gdi)
            self.assertNotIn(f"APPLE_AGX_FAIL_CLOSED_2({entrypoint}", fail_closed)

        self.assertIn("PrivateDriverDataSize", gdi)
        self.assertIn("APPLE_AGX_GDI_ALLOCATION_VERSION", gdi)
        self.assertIn("ExAllocatePool2", gdi)
        self.assertIn("ExFreePoolWithTag", gdi)
        self.assertNotIn("AllocationInfo->FlagsWddm2.CpuVisible", gdi)
        self.assertNotIn("AllocationInfo->FlagsWddm2.Cached", gdi)
        self.assertIn("AllocationInfo->Size", gdi)
        self.assertIn("AllocationInfo->PitchAlignedSize", gdi)
        self.assertIn("AllocationInfo->PhysicalAdapterIndex = 0", gdi)
        self.assertIn("adapter->GdiMemoryReady", gdi)
        self.assertIn("GdiMemoryReady", header)
        self.assertIn("DescribeAllocation->Width", gdi)
        self.assertIn("DescribeAllocation->Height", gdi)
        self.assertIn("DescribeAllocation->Format", gdi)
        self.assertIn("DescribeAllocation->RefreshRate.Numerator = 0", gdi)
        self.assertIn("DescribeAllocation->RefreshRate.Denominator = 1", gdi)

        # Allocation ownership is advertised only with the implemented
        # RenderKm/Patch/submission/fence-completion group.
        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]
        driver_caps = query.index("DXGKQAITYPE_DRIVERCAPS")
        next_case = query.index("DXGKQAITYPE_WDDMDEVICECAPS", driver_caps)
        caps = query[driver_caps:next_case]
        self.assertIn("SupportKernelModeCommandBuffer", caps)

    def test_gdi_allocation_has_truthful_wddm2_segment_contract(self):
        gdi = self.read("src/gdi_windows.c")

        self.assertIn("APPLE_AGX_GDI_LOCAL_SEGMENT_SET", gdi)
        self.assertIn("APPLE_AGX_WDDM_PAGE_SIZE_64K", gdi)
        self.assertIn("SupportedWriteSegmentSet", gdi)
        self.assertIn("SupportedReadSegmentSet", gdi)
        self.assertIn("EvictionSegmentSet", gdi)
        self.assertIn("EvictionSegmentSet = 0", gdi)
        self.assertIn("FlagsWddm2.AccessedPhysically = 1", gdi)
        self.assertNotIn("FlagsWddm2.MapApertureCpuVisible = 1", gdi)
        self.assertIn("AppleAgxAlignAllocation64K", gdi)
        self.assertIn("*AlignedSize = 0;", gdi)

    def test_renderkm_initial_patch_and_repatch_share_checked_translation(self):
        gdi = self.read("src/gdi_windows.c")

        self.assertIn("AppleAgxGdiApplyPatchLocation", gdi)
        self.assertIn("allocation->SegmentId == 0u && AllowNonResident", gdi)
        self.assertIn("AppleAgxLocalSegmentAddressToGpuVa", gdi)
        self.assertIn("patches[patchesUsed + patchIndex]", gdi)
        self.assertIn("dmaUsed + recordBytes, TRUE", gdi)
        self.assertIn("Patch->DmaBufferSubmissionEndOffset, FALSE", gdi)

    def test_open_allocation_owns_device_specific_handles(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        device = self.read("src/device_context_windows.c")
        fail_closed = self.read("src/fail_closed.c")

        self.assertIn("APPLE_AGX_OPEN_ALLOCATION", header)
        self.assertIn("AllocationCount", header)
        self.assertIn("AppleAgxDdiOpenAllocation", device)
        self.assertIn("AppleAgxDdiCloseAllocation", device)
        self.assertIn("hDeviceSpecificAllocation", device)
        self.assertIn("InterlockedIncrement", device)
        self.assertIn("InterlockedDecrement", device)
        self.assertNotIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiOpenAllocation", fail_closed
        )
        self.assertNotIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiCloseAllocation", fail_closed
        )
        self.assertIn(r'<ClCompile Include="src\device_context_windows.c" />', project)

    def test_gdi_querysegment4_contract_is_complete_before_publication(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")
        segment = self.read("src/segment_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn(r"src\segment_windows.c", project)
        self.assertIn("DXGKQAITYPE_QUERYSEGMENT4", adapter)
        self.assertIn("AppleAgxDdiQuerySegment4", adapter)
        self.assertIn("APPLE_AGX_VIDMM_MEMORY_STATE", header)
        self.assertIn("APPLE_AGX_GDI_SEGMENT_COUNT 2u", header)

        # WDDM 2.x asks for the count first, then supplies a strided array.
        self.assertIn("output->NbSegment = APPLE_AGX_GDI_SEGMENT_COUNT", segment)
        self.assertIn("output->pSegmentDescriptor == NULL", segment)
        self.assertIn("output->SegmentDescriptorStride", segment)

        # Nothing is advertised until memory, paging, and UAT form one contract.
        self.assertIn("state->ApertureReady", segment)
        self.assertIn("state->PagingReady", segment)
        self.assertIn("state->UatReady", segment)

        # The portable topology is the single source of truth for the
        # 4-KiB software aperture and 64-KiB local-memory descriptors.
        self.assertIn("AppleAgxPhysicalTopologyDescribe", segment)
        self.assertIn("Descriptor->Flags.Aperture", segment)
        self.assertIn("Descriptor->Flags.Use64KBPages", segment)
        self.assertIn("Descriptor->Flags.PopulatedFromSystemMemory", segment)
        self.assertIn("output->SegmentDescriptorStride", segment)

        # The portable GDI pool is part of the admission build, so its memory
        # lifecycle implementation must not be compiled out underneath it.
        self.assertIn(r'<ClCompile Include="..\shared\src\apple_agx_memory.c" />',
                      project)

    def test_windows_gdi_pool_has_atomic_adapter_lifetime(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")
        segment = self.read("src/segment_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn(r'<ClCompile Include="src\memory_windows.c" />', project)
        self.assertIn("APPLE_AGX_GDI_MEMORY_POOL GdiMemoryPool", header)
        self.assertIn("APPLE_AGX_MEMORY_IO GdiMemoryIo", header)
        self.assertIn("APPLE_AGX_RESIDENCY_CONTEXT RenderResidency", header)
        self.assertIn(
            "APPLE_AGX_RENDER_CONTEXT_ID J313_AGX_G2_CONTEXT_ID", header
        )
        self.assertIn(r"..\shared\src\apple_agx_residency.c", project)
        self.assertIn("AppleAgxWindowsGdiMemoryPoolCreate", segment)
        self.assertIn("AppleAgxGdiMemoryPoolCreate", segment)
        self.assertIn("AppleAgxResidencyContextCreate", segment)
        self.assertIn("AppleAgxResidencyMap64K", segment)
        self.assertIn("APPLE_AGX_RESIDENCY_GEM_VA_BASE", segment)
        self.assertNotIn("MemoryGpuBase.QuadPart", segment)
        self.assertNotIn("MemoryCpuBase.QuadPart", segment)
        self.assertNotIn("MemorySegmentReady = TRUE", segment)
        self.assertIn("UatReady = TRUE", segment)
        self.assertIn("AppleAgxResidencyUnmap64K", segment)
        self.assertIn("AppleAgxResidencyContextDestroy", segment)
        self.assertIn("AppleAgxWindowsGdiMemoryPoolDestroy", segment)
        self.assertIn("APPLE_AGX_GDI_POOL_SIZE", header)
        self.assertRegex(
            adapter,
            r"AppleAgxWindowsGdiMemoryPoolCreate\(\s*"
            r"adapter,\s*APPLE_AGX_GDI_POOL_SIZE\)",
        )
        create = adapter.index("AppleAgxWindowsGdiMemoryPoolCreate")
        admitted = adapter.index("AppleAgxStartAdmitted", create)
        self.assertLess(create, admitted)
        self.assertGreaterEqual(
            adapter.count("AppleAgxWindowsGdiMemoryPoolDestroy(adapter)"), 2
        )
        stop = adapter.index("AppleAgxDdiStopDevice")
        remove = adapter.index("AppleAgxDdiRemoveDevice")
        reset = adapter.index("AppleAgxDdiResetDevice")
        self.assertIn(
            "AppleAgxWindowsGdiMemoryPoolDestroy(adapter)",
            adapter[stop:remove],
        )
        self.assertIn(
            "AppleAgxWindowsGdiMemoryPoolDestroy(adapter)",
            adapter[remove:reset],
        )
        reset_body = adapter[reset:adapter.index("AppleAgxDdiUnload", reset)]
        self.assertNotIn("AppleAgxBackendRuntimeStop", reset_body)
        self.assertNotIn("AppleAgxWindowsGdiMemoryPoolDestroy", reset_body)
        self.assertNotIn("AppleAgxReleaseMmioMapping", reset_body)
        self.assertNotIn("KeWaitForSingleObject", reset_body)
        self.assertIn("InterlockedExchange", reset_body)

    def test_aperture_translation_is_advertised_only_when_ready(self):
        project = self.read("AppleAgx.vcxproj")
        paging = self.read("src/paging_windows.c")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"..\shared\src\apple_agx_aperture.c", project)
        self.assertIn(r"..\shared\include\apple_agx_aperture.h", project)
        self.assertIn("AppleAgxDdiBuildPagingBuffer", paging)
        self.assertIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT", paging)
        self.assertNotIn("DXGK_OPERATION_MAP_APERTURE_SEGMENT2", paging)
        self.assertIn("DXGK_OPERATION_UNMAP_APERTURE_SEGMENT", paging)
        self.assertIn("SupportKernelModeCommandBuffer = 0", adapter)

    def test_fail_closed_scheduler_callbacks_leave_a_diagnostic_receipt(self):
        fail_closed = self.read("src/fail_closed.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("APPLE_AGX_FAIL_CLOSED_ADAPTER_2", fail_closed)
        for callback_id in (7,):
            self.assertIn(f", {callback_id},", fail_closed)
        for callback_id in (1, 2, 3, 4, 5, 6):
            self.assertNotIn(f", {callback_id},", fail_closed)
        self.assertIn("Wom1FailClosedCallbackId", diagnostics)
        self.assertIn("Wom1FailClosedStatus", diagnostics)
        self.assertIn("AppleAgxRecordFailClosedAdapterBoundary", header)

    def test_lifecycle_qualification_build_excludes_downstream_agx_modules(self):
        project = self.read("AppleAgx.vcxproj")
        hardware_sources = (
            "src\\power.c",
            "src\\mmio.c",
            "src\\firmware_transport.c",
            "src\\uat_publication_windows.c",
            "..\\shared\\src\\apple_agx_rtkit.c",
            "..\\shared\\src\\apple_agx_device_control.c",
            "..\\shared\\src\\apple_agx_uat.c",
            "..\\shared\\src\\apple_agx_initdata.c",
        )
        for source in hardware_sources:
            self.assertRegex(
                project,
                rf'<ClCompile Include="{re.escape(source)}" '
                r'Condition="\'\$\(AppleAgxLifecycleQualification\)\'!='
                r"'true'\" />",
            )

        for admission_source in (
            "src\\driver.c",
            "src\\fail_closed.c",
            "src\\adapter.c",
            "src\\resources.c",
            "src\\diagnostics.c",
            "src\\driver_diagnostics.c",
            "src\\memory_windows.c",
            "..\\shared\\src\\apple_agx_state.c",
        ):
            self.assertIn(f'<ClCompile Include="{admission_source}" />', project)

    def test_lifecycle_qualification_admits_start_without_hardware_access(self):
        adapter = self.read("src/adapter.c")
        header = self.read("include/apple_agx_driver.h")
        validation = adapter.index("AppleAgxStartStateValidated")
        lifecycle = adapter.index(
            "#ifdef APPLE_AGX_G2_LIFECYCLE_QUALIFICATION", validation
        )
        admitted = adapter.index("AppleAgxStartAdmitted", lifecycle)
        success = adapter.index("return STATUS_SUCCESS;", admitted)
        fallback = adapter.index("AppleAgxStartFailClosed", success)

        self.assertLess(validation, lifecycle)
        self.assertLess(lifecycle, admitted)
        self.assertLess(admitted, success)
        self.assertLess(success, fallback)
        self.assertIn("AppleAgxStartAdmitted", header)
        self.assertNotIn("MmMapIoSpace", adapter[lifecycle:fallback])
        self.assertNotIn("WRITE_REGISTER", adapter[lifecycle:fallback])

    def test_start_is_read_only_and_advertises_no_output_or_render_node(self):
        adapter = self.read("src/adapter.c")
        self.assertIn("*NumberOfVideoPresentSources = 0", adapter)
        self.assertIn("*NumberOfChildren = 0", adapter)
        self.assertIn("AppleAgxValidateTranslatedResources", adapter)
        self.assertIn("return STATUS_NOT_SUPPORTED", adapter)
        for unsafe in (
            "WRITE_REGISTER", "MmMapIoSpace", "MmMapIoSpaceEx",
            "DxgkCbMapMemory", "AppleAgxStateTakeFirmwareOwnership",
        ):
            self.assertNotIn(unsafe, adapter)

    def test_resource_parser_requires_exact_contract(self):
        resources = self.read("src/resources.c")
        generated = "j313_agx_g2.generated.h"
        self.assertIn(generated, resources)
        self.assertIn("J313_AGX_G2_SGX_MMIO_BASE", resources)
        self.assertIn("J313_AGX_G2_SGX_MMIO_SIZE", resources)
        self.assertIn("J313_AGX_G2_POWER_BROKER_BASE", resources)
        self.assertIn("J313_AGX_G2_POWER_BROKER_SIZE", resources)
        self.assertIn("J313_AGX_G2_HANDOFF_BASE", resources)
        self.assertIn("J313_AGX_G2_HANDOFF_SIZE", resources)
        self.assertIn("seenSgxMemory", resources)
        self.assertIn("seenGpuMemory", resources)
        self.assertIn("seenPowerBrokerMemory", resources)
        self.assertIn("seenHandoffMemory", resources)
        self.assertIn("J313_AGX_G2_INTERRUPT_ROUTE_COUNT", resources)
        self.assertIn("CmResourceTypeMemory", resources)
        self.assertIn("CmResourceTypeInterrupt", resources)
        self.assertIn("CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE", resources)

    def test_resource_parser_requires_exclusive_resource_ownership(self):
        resources = self.read("src/resources.c")
        self.assertGreaterEqual(
            resources.count(
                "descriptor->ShareDisposition != CmResourceShareDeviceExclusive"
            ),
            2,
        )

    def test_resource_parser_uses_translated_interrupt_semantics(self):
        resources = self.read("src/resources.c")

        self.assertIn("CmResourceTypeDevicePrivate", resources)
        self.assertIn("devicePrivateCount", resources)
        self.assertIn("J313_AGX_G2_MEMORY_RESOURCE_COUNT", resources)
        self.assertIn(
            "#define J313_AGX_G2_DEVICE_PRIVATE_RESOURCE_COUNT "
            "J313_AGX_G2_MEMORY_RESOURCE_COUNT",
            resources,
        )
        self.assertIn("descriptor->u.Interrupt.Affinity == 0", resources)
        self.assertIn("AppleAgxRecordTranslatedInterrupt", resources)
        self.assertNotIn("AppleAgxInterruptRoutes", resources)
        self.assertNotIn(".GuestIntId != Vector", resources)
        self.assertNotIn("descriptor->u.DevicePrivate", resources)

    def test_sources_contain_no_gpu_write_path(self):
        sources = "\n".join(
            path.read_text()
            for path in sorted((WINDOWS / "src").glob("*.c"))
            if path.name not in (
                "power.c", "mmio.c", "firmware_transport.c",
                "uat_publication_windows.c", "platform_owner_windows.c",
            )
        )
        for unsafe in (
            "WRITE_REGISTER", "MmMapIoSpace", "MmMapIoSpaceEx",
            "DxgkCbMapMemory",
        ):
            self.assertNotIn(unsafe, sources)

        scheduler = self.read("src/scheduler_windows.c")
        self.assertIn("DxgkCbSynchronizeExecution", scheduler)
        self.assertIn("DxgkCbNotifyInterrupt", scheduler)
        self.assertIn("DxgkCbQueueDpc", scheduler)
        for unsafe in (
            "WRITE_REGISTER", "MmMapIoSpace", "MmMapIoSpaceEx",
            "DxgkCbMapMemory", "DxgkCbWriteDeviceSpace",
        ):
            self.assertNotIn(unsafe, scheduler)

    def test_preempt_command_uses_dispatch_level_spinlock_contract(self):
        scheduler = self.read("src/scheduler_windows.c")
        start = scheduler.index("AppleAgxDdiPreemptCommand(")
        end = scheduler.index("AppleAgxDdiQueryDependentEngineGroup(", start)
        preempt = scheduler[start:end]

        self.assertIn("KeAcquireSpinLockAtDpcLevel", preempt)
        self.assertIn("KeReleaseSpinLockFromDpcLevel", preempt)
        self.assertNotIn("KeAcquireSpinLock(", preempt)

    def test_per_engine_tdr_is_advertised_only_with_real_recovery(self):
        adapter = self.read("src/adapter.c")
        scheduler = self.read("src/scheduler_windows.c")
        fail_closed = self.read("src/fail_closed.c")

        start = adapter.index("AppleAgxDdiQueryAdapterInfo(")
        query = adapter[start:]
        driver_caps = query.index("DXGKQAITYPE_DRIVERCAPS")
        next_case = query.index("DXGKQAITYPE_WDDMDEVICECAPS", driver_caps)
        caps = query[driver_caps:next_case]

        self.assertIn("caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;", caps)
        self.assertIn("caps->SupportPerEngineTDR = TRUE;", caps)
        self.assertNotIn("AppleAgxDdiResetFromTimeout", fail_closed)
        self.assertIn("DependentNodeOrdinalMask = 1ULL;", scheduler)
        recovery = self.read("src/recovery_windows.c")
        self.assertIn("AppleAgxDdiResetFromTimeout(", recovery)
        self.assertIn("AppleAgxDdiRestartFromTimeout(", recovery)
        self.assertIn("AppleAgxDdiResetEngine(", recovery)
        self.assertIn("AppleAgxWindowsBackendStop", recovery)
        self.assertIn("AppleAgxWindowsBackendStart", recovery)
        self.assertIn("AppleAgxRecoveryCanReportEngineReset", recovery)
        self.assertIn("AppleAgxRecoveryCanReportAdapterReset", recovery)
        self.assertIn("AppleAgxRecoveryCanReportRestart", recovery)
        self.assertNotIn("DXGK_INTERRUPT_DMA_COMPLETED", recovery)
        self.assertIn("AppleAgxDdiCollectDbgInfo(", recovery)
        self.assertIn("RtlZeroMemory(CollectDbgInfo->pBuffer", recovery)
        self.assertNotIn("AppleAgxDdiCollectDbgInfo", fail_closed)
        self.assertIn("#pragma alloc_text(PAGE, AppleAgxDdiResetEngine)", recovery)
        self.assertIn("#pragma alloc_text(PAGE, AppleAgxDdiQueryEngineStatus)", recovery)
        self.assertIn("#pragma alloc_text(PAGE, AppleAgxDdiResetFromTimeout)", recovery)
        self.assertIn("#pragma alloc_text(PAGE, AppleAgxDdiRestartFromTimeout)", recovery)
        stop = recovery[
            recovery.index("static NTSTATUS AppleAgxRecoveryStop("):
            recovery.index("static BOOLEAN AppleAgxRecoveryRuntimeReady(")
        ]
        self.assertLess(
            stop.index("AppleAgxSubmissionAdmissionStop(Adapter)"),
            stop.index("AppleAgxCloseAscIrqIngress(Adapter)"),
        )
        self.assertLess(
            stop.index("AppleAgxCloseAscIrqIngress(Adapter)"),
            stop.index("AppleAgxRecoverySnapshotLocked"),
        )
        for unsafe in (
            "WRITE_REGISTER", "MmMapIoSpace", "MmMapIoSpaceEx",
            "DxgkCbMapMemory", "DxgkCbWriteDeviceSpace",
        ):
            self.assertNotIn(unsafe, scheduler)

    def test_nonproduction_tdr_path_remains_linked_and_hardware_inert(self):
        adapter = self.read("src/adapter.c")
        platform = self.read("src/platform_ops_windows.c")
        backend = self.read("src/backend_windows.c")

        self.assertIn("caps->SupportPerEngineTDR = FALSE;", adapter)
        self.assertIn("#else", adapter[:adapter.index("AppleAgxDdiAddDevice(")])
        self.assertIn("return STATUS_NOT_SUPPORTED;", adapter)
        self.assertIn(
            "#if !defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)", platform
        )
        self.assertIn("return STATUS_NOT_SUPPORTED;", platform)
        stop = backend[backend.index("AppleAgxWindowsBackendStop("):]
        self.assertIn("#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)", stop)

    def test_preemption_is_not_advertised_before_hardware_quiesce_exists(self):
        adapter = self.read("src/adapter.c")
        start = adapter.index("DXGKQAITYPE_DRIVERCAPS")
        end = adapter.index("DXGKQAITYPE_QUERYSEGMENT4", start)
        caps = adapter[start:end]

        self.assertIn("caps->SchedulingCaps.PreemptionAware = 0;", caps)
        self.assertIn(
            "D3DKMDT_GRAPHICS_PREEMPTION_NONE", caps
        )
        self.assertNotIn(
            "D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY", caps
        )

    def test_render_only_scheduler_contract_completes_submitted_fences(self):
        adapter = self.read("src/adapter.c")
        scheduler = self.read("src/scheduler_windows.c")
        fail_closed = self.read("src/fail_closed.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("caps->SchedulingCaps.MultiEngineAware = 1;", adapter)
        self.assertIn("SupportKernelModeCommandBuffer = 0", adapter)
        self.assertIn("APPLE_AGX_SUBMISSION_QUEUE SubmissionQueue;", header)
        self.assertIn("AppleAgxDdiSubmitCommand(", scheduler)
        self.assertIn("DXGK_INTERRUPT_DMA_COMPLETED", scheduler)
        self.assertIn("AppleAgxSubmissionQueueAccept", scheduler)
        self.assertIn("AppleAgxSubmissionQueueCommitCompletion", scheduler)
        self.assertIn("AppleAgxSchedulerCompleteFence", scheduler)
        self.assertNotIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiSubmitCommand,", fail_closed
        )

    def test_submit_resources_are_preallocated_to_required_dma_queue_depth(self):
        adapter = self.read("src/adapter.c")
        scheduler = self.read("src/scheduler_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn(
            "AppleAgxSubmissionResourcesInitialize(\n"
            "      adapter, DxgkStartInfo->RequiredDmaQueueEntry)",
            adapter,
        )
        self.assertIn("*SubmissionEntries;", header)
        self.assertIn("SubmissionEntryCount;", header)
        self.assertIn("ExAllocatePool2(POOL_FLAG_NON_PAGED", scheduler)
        self.assertIn("AppleAgxSubmissionQueueInitialize", scheduler)
        self.assertIn("AppleAgxSubmissionResourcesDestroy(adapter)", adapter)
        self.assertIn("RequiredDmaQueueEntry == 0", scheduler)

    def test_submit_path_uses_one_preallocated_passive_worker(self):
        scheduler = self.read("src/scheduler_windows.c")
        paging = self.read("src/paging_windows.c")
        header = self.read("include/apple_agx_driver.h")

        scheduler_submit = scheduler[
            scheduler.index("AppleAgxDdiSubmitCommand("):
            scheduler.index("AppleAgxDdiQueryCurrentFence(")
        ]
        paging_submit = paging[paging.index("AppleAgxSubmitPagingCommand("):]

        self.assertIn("PIO_WORKITEM SubmissionWorkItem;", header)
        self.assertIn("KEVENT SubmissionWorkerIdle;", header)
        self.assertIn("IoAllocateWorkItem(Adapter->PhysicalDeviceObject)", scheduler)
        self.assertIn("IoQueueWorkItem(Adapter->SubmissionWorkItem", scheduler)
        self.assertNotIn("ExAllocatePool2", scheduler_submit)
        self.assertNotIn("IoAllocateWorkItem", scheduler_submit)
        self.assertNotIn("ExAllocatePool2", paging_submit)
        self.assertNotIn("IoAllocateWorkItem", paging_submit)

    def test_accepted_submission_failure_retains_fifo_for_reset(self):
        scheduler = self.read("src/scheduler_windows.c")
        worker = scheduler[
            scheduler.index("static VOID AppleAgxSubmissionWorker("):
            scheduler.index("BOOLEAN AppleAgxBackendCompleteWindows(")
        ]

        failure = worker[worker.index("if (status == STATUS_PENDING)"):]
        self.assertNotIn("AppleAgxFaultSubmission", failure)
        self.assertIn("InterlockedExchange(&adapter->ResetRequested, 1)", failure)
        self.assertIn("AppleAgxSubmissionWorkerIdle(adapter)", failure)

    def test_paging_submit_pairs_each_private_record_with_one_dma_marker(self):
        paging = self.read("src/paging_windows.c")
        submit = paging[
            paging.index("NTSTATUS AppleAgxSubmitPagingCommand("):
            paging.index("NTSTATUS AppleAgxExecutePagingSubmission(")
        ]

        self.assertIn("count > MAXULONG / sizeof(APPLE_AGX_PAGING_DMA_MARKER)", submit)
        self.assertIn(
            "dmaBytes != count * sizeof(APPLE_AGX_PAGING_DMA_MARKER)",
            submit,
        )

    def test_backend_runtime_keeps_windows_fifo_as_single_fence_owner(self):
        adapter = self.read("src/adapter.c")
        scheduler = self.read("src/scheduler_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("APPLE_AGX_BACKEND_RUNTIME BackendRuntime;", header)
        self.assertIn("AppleAgxBackendRuntimeInitialize(&adapter->BackendRuntime", adapter)
        self.assertIn("AppleAgxBackendSubmissionFromEntry(", scheduler)
        self.assertIn("AppleAgxBackendRuntimeSubmit(", scheduler)
        self.assertIn("status = backendResult == AppleAgxBackendRuntimeResultOk", scheduler)
        self.assertIn("? STATUS_PENDING", scheduler)
        self.assertIn("AppleAgxBackendCompleteWindows(", scheduler)
        completion = scheduler[scheduler.index("AppleAgxBackendCompleteWindows("):]
        self.assertIn("AppleAgxCompleteSubmission(adapter, SubmissionFence", completion)
        self.assertIn("AppleAgxScheduleSubmissionWorker(adapter)", completion)
        self.assertNotIn("APPLE_AGX_BACKEND_SUBMISSION_QUEUE", header)

    def test_windows_backend_glue_is_fail_closed_until_platform_io_exists(self):
        adapter = self.read("src/adapter.c")
        backend = self.read("src/backend_windows.c")
        header = self.read("include/apple_agx_driver.h")
        project = self.read("AppleAgx.vcxproj")
        self.assertIn("APPLE_AGX_BACKEND_IO BackendIo;", header)
        self.assertIn("APPLE_AGX_BACKEND_IO BackendPlatformIo;", header)
        self.assertIn("BOOLEAN BackendRuntimeStarted;", header)
        self.assertIn("AppleAgxWindowsBackendStart", header)
        self.assertIn("AppleAgxWindowsBackendStop", header)
        self.assertIn('src\\backend_windows.c', project)
        start = adapter[adapter.index("AppleAgxDdiStartDevice("):
                        adapter.index("AppleAgxDdiStopDevice(")]
        bridge = start.index("AppleAgxBackendMemoryBridgeInitialize(")
        runtime = start.index("AppleAgxWindowsBackendStart(adapter)")
        admitted = start.index("AppleAgxStartAdmitted", runtime)
        self.assertLess(bridge, runtime)
        self.assertLess(runtime, admitted)
        self.assertIn("#if defined(APPLE_AGX_WINDOWS_PRODUCTION_BACKEND)", backend)
        self.assertIn("AppleAgxWindowsBackendPopulatePlatformIo", backend)
        self.assertIn("return STATUS_NOT_SUPPORTED;", backend)
        self.assertIn("AppleAgxBackendRuntimeStart", backend)

    def test_windows_backend_glue_uses_exact_memory_bridge_and_stop_order(self):
        adapter = self.read("src/adapter.c")
        backend = self.read("src/backend_windows.c")
        scheduler = self.read("src/scheduler_windows.c")
        for callback in ("AppleAgxBackendMemoryBridgeBorrow",
                         "AppleAgxBackendMemoryBridgeRelease",
                         "AppleAgxBackendMemoryBridgeResolve",
                         "AppleAgxBackendMemoryBridgeFlushForDevice",
                         "AppleAgxBackendMemoryBridgeFlushForCpu"):
            self.assertIn(callback, backend)
        self.assertIn("AppleAgxBackendMemoryBridgeMarkSubmitted", backend)
        self.assertIn("AppleAgxBackendMemoryBridgeMarkCompleted", scheduler)
        self.assertNotIn("AppleAgxBackendMemoryBridgeMarkAborted", backend)
        for callback, next_callback in (
            ("AppleAgxDdiStopDevice(", "AppleAgxDdiRemoveDevice("),
            ("AppleAgxDdiRemoveDevice(", "AppleAgxDdiDispatchIoRequest(")):
            body = adapter[adapter.index(callback):adapter.index(next_callback)]
            self.assertLess(body.index("AppleAgxWindowsBackendStop(adapter)"),
                            body.index("AppleAgxWindowsGdiMemoryPoolDestroy(adapter)"))

    def test_platform_provider_release_invalidates_borrowed_configuration(self):
        provider = self.read("src/platform_provider_windows.c")
        release = provider[
            provider.index("AppleAgxWindowsBackendReleasePlatformIo("):
        ]

        self.assertIn(
            "RtlZeroMemory(&Adapter->BackendPlatformProviderConfig,", release
        )
        self.assertIn(
            "Adapter->BackendPlatformProviderConfigReady = FALSE;", release
        )
        destroy = release.index("AppleAgxPlatformProviderDestroy(")
        failure = release.index("return STATUS_DEVICE_HARDWARE_ERROR;", destroy)
        clear = release.index(
            "RtlZeroMemory(&Adapter->BackendPlatformProviderConfig,"
        )
        self.assertLess(failure, clear)

    def test_windows_platform_transport_is_exact_and_fail_closed(self):
        project = self.read("AppleAgx.vcxproj")
        source = self.read("src/platform_transport_windows.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn('src\\platform_transport_windows.c', project)
        self.assertIn("APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT", header)
        self.assertIn(
            "AppleAgxPlatformTransportValidateFlushForDevice", source
        )
        self.assertIn("AppleAgxPlatformTransportValidateFlushForCpu", source)
        self.assertIn("AppleAgxPlatformTransportValidatePublishU32", source)
        self.assertIn("AppleAgxPlatformTransportValidateReadU32", source)
        self.assertNotIn("InterlockedExchange", source)
        self.assertIn("*Address = Value;", source)
        self.assertIn("KeMemoryBarrier", source)
        self.assertIn("return APPLE_AGX_BACKEND_FALSE;", source)
        self.assertNotIn("WRITE_REGISTER", source)

    def test_adapter_owns_every_borrowed_platform_provider_object(self):
        header = self.read("include/apple_agx_driver.h")
        owner = header[
            header.index("typedef struct _APPLE_AGX_WINDOWS_PLATFORM_OWNER"):
            header.index("} APPLE_AGX_WINDOWS_PLATFORM_OWNER;")
        ]

        for field in (
            "APPLE_AGX_INITDATA_MEMORY_GRAPH Initdata;",
            "APPLE_AGX_WINDOWS_UAT_PUBLICATION UatPublication;",
            "APPLE_AGX_UAT_PUBLICATION_IO UatPublicationIo;",
            "APPLE_AGX_RENDER_PROVIDER RenderProvider;",
            "APPLE_AGX_BACKEND_IO RenderIo;",
            "APPLE_AGX_MAPPING_STATE SgxMapping;",
            "APPLE_AGX_POWER_SESSION PowerSession;",
            "APPLE_AGX_WINDOWS_ASC_TRANSPORT AscTransport;",
            "APPLE_AGX_ASC_IO AscIo;",
            "APPLE_AGX_RTKIT_SESSION RtkitSession;",
            "APPLE_AGX_GFX_HANDOFF_STATE Handoff;",
            "APPLE_AGX_FIRMWARE_PROVIDER FirmwareProvider;",
            "APPLE_AGX_FIRMWARE_IO FirmwareIo;",
            "APPLE_AGX_WINDOWS_PLATFORM_TRANSPORT Transport;",
            "APPLE_AGX_PLATFORM_TRANSPORT_IO TransportIo;",
            "APPLE_AGX_G13_QUEUE_RUNTIME_IO QueueRuntimeIo;",
        ):
            self.assertIn(field, owner)
        self.assertIn(
            "APPLE_AGX_WINDOWS_PLATFORM_OWNER PlatformOwner;", header
        )

    def test_submission_admission_pins_owners_when_backend_stop_fails(self):
        adapter = self.read("src/adapter.c")
        for callback, next_callback in (
            ("AppleAgxDdiStopDevice(", "AppleAgxDdiRemoveDevice("),
            ("AppleAgxDdiRemoveDevice(", "AppleAgxDdiDispatchIoRequest("),
        ):
            body = adapter[adapter.index(callback):adapter.index(next_callback)]
            self.assertLess(
                body.index("AppleAgxSubmissionAdmissionStop"),
                body.index("AppleAgxWindowsBackendStop"),
            )
            self.assertLess(
                body.index("AppleAgxWindowsBackendStop"),
                body.index("AppleAgxSubmissionResourcesDestroy"),
            )
            self.assertRegex(
                body,
                r"AppleAgxWindowsBackendStop[\s\S]{0,240}"
                r"if\s*\(!NT_SUCCESS\(cleanupStatus\)\)\s*"
                r"return\s+cleanupStatus",
            )

    def test_runta_failure_has_one_runtime_owned_quiesce_path(self):
        backend = self.read("src/backend_windows.c")
        run_ta = backend[
            backend.index("AppleAgxWindowsBackendRunTa("):
            backend.index("static APPLE_AGX_BACKEND_BOOL AppleAgxWindowsBackendQueuesStop(")
        ]
        self.assertNotIn("Queues.Stop", run_ta)

    def test_completion_prepares_every_fallible_receipt_before_report(self):
        scheduler = self.read("src/scheduler_windows.c")
        prepare = scheduler[
            scheduler.index("BOOLEAN AppleAgxPrepareSubmissionCompletion("):
            scheduler.index("BOOLEAN AppleAgxCompleteSubmission(")
        ]
        report = scheduler[
            scheduler.index("BOOLEAN AppleAgxCompleteSubmission("):
            scheduler.index("static UINT AppleAgxTranslateSubmitFlags(")
        ]
        interrupt = scheduler[
            scheduler.index("static BOOLEAN AppleAgxNotifyCompletionAtInterrupt("):
            scheduler.index("BOOLEAN AppleAgxPrepareSubmissionCompletion(")
        ]

        claim = prepare.index("AppleAgxSubmissionQueueClaimCompletion(")
        local_commit = prepare.index("AppleAgxSchedulerCompleteFence(")
        queue_commit = prepare.index("AppleAgxSubmissionQueueCommitCompletion(")
        self.assertLess(claim, local_commit)
        self.assertLess(local_commit, queue_commit)
        self.assertIn("AppleAgxSubmissionQueueReleaseCompletion(", prepare)
        self.assertIn("DxgkCbSynchronizeExecution(", report)
        self.assertLess(
            interrupt.index("DxgkCbNotifyInterrupt("),
            interrupt.index("DxgkCbQueueDpc("),
        )
        after_notify = interrupt[interrupt.index("DxgkCbNotifyInterrupt("):]
        self.assertNotIn("AppleAgxCompletionTransactionAdvance(", after_notify)
        self.assertIn("AppleAgxCompletionTransactionMarkReported(", after_notify)
        self.assertLess(
            after_notify.index("AppleAgxCompletionTransactionMarkReported("),
            after_notify.index("DxgkCbQueueDpc("),
        )

    def test_backend_completion_cannot_restart_worker_during_stop(self):
        scheduler = self.read("src/scheduler_windows.c")
        completion = scheduler[
            scheduler.index("AppleAgxBackendCompleteWindows("):
            scheduler.index("typedef struct _APPLE_AGX_PREEMPTION_NOTIFICATION")
        ]
        self.assertIn("AppleAgxScheduleSubmissionWorker(adapter)", completion)
        schedule = scheduler[
            scheduler.index("AppleAgxScheduleSubmissionWorker("):
            scheduler.index("AppleAgxSubmissionResourcesInitialize(")
        ]
        self.assertIn("!Adapter->SubmissionWorkerStopping", schedule)

    def test_backend_memory_retires_before_irreversible_windows_report(self):
        scheduler = self.read("src/scheduler_windows.c")
        completion = scheduler[
            scheduler.index("BOOLEAN AppleAgxBackendCompleteWindows("):
            scheduler.index("BOOLEAN AppleAgxBackendRetireWindows(")
        ]
        prepare = completion.index("AppleAgxPrepareSubmissionCompletion(")
        retire = completion.index("AppleAgxBackendMemoryBridgeMarkCompleted(")
        notify = completion.index("AppleAgxCompleteSubmission(")
        restart = completion.index("AppleAgxScheduleSubmissionWorker(")
        self.assertLess(prepare, retire)
        self.assertLess(retire, notify)
        self.assertLess(retire, restart)
        self.assertNotIn("AppleAgxBackendMemoryBridgeMarkAborted(", completion)

    def test_scheduler_only_software_completes_no_effect_work_and_notifies_dpc(self):
        adapter = self.read("src/adapter.c")
        scheduler = self.read("src/scheduler_windows.c")

        self.assertIn("AppleAgxSubmissionMayCompleteInSoftware", scheduler)
        self.assertIn("DxgkCbNotifyDpc", adapter)

    def test_memory_lifecycle_core_is_always_wdk_compiled_but_not_started(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"..\shared\src\apple_agx_memory.c", project)
        self.assertIn(r"..\shared\include\apple_agx_memory.h", project)
        self.assertNotIn("AppleAgxMemoryAllocate", adapter)

    def test_uat_memory_owner_is_wdk_compiled_but_disconnected(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"..\shared\src\apple_agx_uat.c", project)
        self.assertIn(r"..\shared\src\apple_agx_uat_table.c", project)
        self.assertIn(r"..\shared\src\apple_agx_uat_memory.c", project)
        self.assertIn(r"..\shared\src\apple_agx_initdata.c", project)
        self.assertIn(r"..\shared\src\apple_agx_initdata_memory.c", project)
        self.assertIn(r"..\shared\src\apple_agx_firmware_status.c", project)
        self.assertIn(r"..\shared\src\apple_agx_channel_info.c", project)
        self.assertIn(r"..\shared\src\apple_agx_channel_memory.c", project)
        self.assertIn(r"..\shared\src\apple_agx_regionc.c", project)
        self.assertIn(r"..\shared\src\apple_agx_uat_publication.c", project)
        self.assertIn(r"..\shared\include\apple_agx_uat.h", project)
        self.assertIn(r"..\shared\include\apple_agx_uat_table.h", project)
        self.assertIn(r"..\shared\include\apple_agx_uat_memory.h", project)
        self.assertIn(r"..\shared\include\apple_agx_initdata.h", project)
        self.assertIn(r"..\shared\include\apple_agx_initdata_memory.h", project)
        self.assertIn(r"..\shared\include\apple_agx_firmware_status.h", project)
        self.assertIn(r"..\shared\include\apple_agx_channel_info.h", project)
        self.assertIn(r"..\shared\include\apple_agx_channel_memory.h", project)
        self.assertIn(r"..\shared\include\apple_agx_regionc.h", project)
        self.assertIn(r"..\shared\include\apple_agx_uat_publication.h", project)
        self.assertNotIn("AppleAgxUatMemoryOwner", adapter)
        self.assertNotIn("AppleAgxUatCreateAddressSpace", adapter)
        self.assertNotIn("AppleAgxInitdataMemoryBuild", adapter)
        self.assertNotIn("AppleAgxFirmwareStatusEncodeG13V13_5", adapter)

    def test_render_platform_provider_slice_is_wdk_compiled(self):
        project = self.read("AppleAgx.vcxproj")

        self.assertIn(r"..\shared\src\apple_agx_render_provider.c", project)
        self.assertIn(r"..\shared\include\apple_agx_render_provider.h", project)

    def test_g13_queue_provider_slice_is_wdk_compiled(self):
        project = self.read("AppleAgx.vcxproj")

        self.assertIn(r"..\shared\src\apple_agx_g13_queue_provider.c", project)
        self.assertIn(r"..\shared\include\apple_agx_g13_queue_provider.h", project)

    def test_wddm3_memory_adapter_uses_adl_device_addresses(self):
        memory_path = WINDOWS / "src" / "memory_windows.c"
        self.assertTrue(memory_path.exists())
        memory = memory_path.read_text()
        project = self.read("AppleAgx.vcxproj")

        self.assertIn(r"src\memory_windows.c", project)
        for callback in (
            "DxgkCbCreatePhysicalMemoryObject",
            "DxgkCbAllocateAdl",
            "DxgkCbMapPhysicalMemory",
            "DxgkCbUnmapPhysicalMemory",
            "DxgkCbFreeAdl",
            "DxgkCbDestroyPhysicalMemoryObject",
        ):
            self.assertIn(callback, memory)
        self.assertIn("RequireContiguous = 1", memory)
        self.assertIn("pAdl->Flags.Contiguous", memory)
        self.assertIn("BasePageNumber", memory)
        self.assertIn("DXGK_ADL *Adl", memory)
        self.assertNotIn("PDXGK_ADL", memory)
        self.assertNotIn("MmGetPhysicalAddress", memory)
        self.assertNotIn("MmAllocateContiguousMemory", memory)
        self.assertNotIn("AppleAgxWindowsMemoryInitialize", self.read("src/adapter.c"))

    def test_uat_publication_transport_is_noncached_and_disconnected(self):
        source_path = WINDOWS / "src" / "uat_publication_windows.c"
        self.assertTrue(source_path.exists())
        source = source_path.read_text()
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")

        self.assertIn(r"src\uat_publication_windows.c", project)
        self.assertIn("AppleAgxWindowsUatPublicationInitialize", source)
        self.assertIn("DxgkCbMapMemory", source)
        self.assertIn("MmNonCached", source)
        self.assertIn("KeMemoryBarrier", source)
        self.assertIn("DxgkCbUnmapMemory", source)
        self.assertNotIn("AppleAgxWindowsUatPublicationInitialize", adapter)

    def test_uat_root_snapshot_profile_is_read_only_and_isolated(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        adapter = self.read("src/adapter.c")
        transport = self.read("src/uat_publication_windows.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()

        self.assertIn("AppleAgxUatSnapshotQualification", project)
        self.assertIn("APPLE_AGX_G2_UAT_SNAPSHOT_QUALIFICATION=1", project)
        self.assertIn("[switch]$UatSnapshotQualification", build)
        self.assertIn("AppleAgx-ARM64-UatSnapshotQualification", workflow)
        self.assertIn(
            "/p:AppleAgxUatSnapshotQualification=${{ matrix.uat_snapshot_qualification }}",
            workflow,
        )

        self.assertIn("AppleAgxReadConfigSnapshot", header)
        self.assertIn("AppleAgxGetGpuRegionAddress", header)
        self.assertIn("AppleAgxGetHandoffRegionAddress", header)
        self.assertIn("AppleAgxWindowsInspectUatRoots", header)
        self.assertIn("AppleAgxRecordUatRootSnapshot", header)
        self.assertNotIn("MmMapIoSpace", transport)
        self.assertNotIn("MmMapIoSpaceEx", transport)
        self.assertIn("DxgkCbMapMemory", transport)
        self.assertIn("DxgkCbUnmapMemory", transport)
        self.assertIn("GpuRegionAddress", transport)
        self.assertIn("AppleAgxUatInspectJ313", transport)

        start = adapter.index(
            "#ifdef APPLE_AGX_G2_UAT_SNAPSHOT_QUALIFICATION"
        )
        end = adapter.index("#endif", start)
        qualification = adapter[start:end]
        for required in (
            "AppleAgxGetPowerBrokerAddress",
            "AppleAgxGetGpuRegionAddress",
            "AppleAgxReadConfigSnapshot",
            "AppleAgxWindowsInspectUatRoots",
            "AppleAgxRecordUatRootSnapshot",
        ):
            self.assertIn(required, qualification)
        self.assertLess(
            qualification.index("AppleAgxReadConfigSnapshot"),
            qualification.index("AppleAgxWindowsInspectUatRoots"),
        )
        for forbidden in (
            "AppleAgxPowerSessionBegin",
            "AppleAgxQualifyRtkitReadyStop",
            "AppleAgxUatPublishJ313",
            "AppleAgxInitdataMemoryBuild",
            "AppleAgxAscSetRun",
            "AppleAgxAscSend",
        ):
            self.assertNotIn(forbidden, qualification)
        for receipt in (
            "Wom1UatConfigStatus",
            "Wom1UatSnapshotStatus",
            "Wom1UatTtbr0Low",
            "Wom1UatTtbr0High",
            "Wom1UatTtbr1Low",
            "Wom1UatTtbr1High",
            "Wom1UatPairValid",
        ):
            self.assertIn(receipt, diagnostics)

    def test_mmio_qualification_is_opt_in_inert_and_fail_closed(self):
        adapter = self.read("src/adapter.c")
        mmio_path = WINDOWS / "src" / "mmio.c"
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")

        self.assertTrue(mmio_path.exists())
        mmio = mmio_path.read_text()
        self.assertIn("AppleAgxMmioQualification", project)
        self.assertIn("APPLE_AGX_G2_MMIO_QUALIFICATION=1", project)
        self.assertIn(r"src\mmio.c", project)
        self.assertIn(r"..\shared\src\apple_agx_mapping.c", project)
        self.assertIn("#ifdef APPLE_AGX_G2_MMIO_QUALIFICATION", adapter)
        self.assertIn("AppleAgxQualifyMmioMapping", adapter)
        self.assertIn("[switch]$MmioQualification", build)
        self.assertIn(
            "/p:AppleAgxMmioQualification=$mmioQualificationValue", build
        )
        self.assertIn("DxgkCbMapMemory", mmio)
        self.assertIn("DxgkCbUnmapMemory", mmio)
        self.assertNotIn("READ_REGISTER", mmio)
        self.assertNotIn("WRITE_REGISTER", mmio)
        self.assertNotIn("MmMapIoSpace", mmio)
        self.assertIn("*NumberOfVideoPresentSources = 0", adapter)
        self.assertIn("*NumberOfChildren = 0", adapter)
        self.assertIn("return STATUS_NOT_SUPPORTED", adapter)

    def test_mmio_qualification_persists_map_subview_unmap_receipts(self):
        adapter = self.read("src/adapter.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        header = self.read("include/apple_agx_driver.h")

        self.assertIn("AppleAgxRecordMmioQualification", header)
        self.assertIn("AppleAgxRecordMmioQualification", diagnostics)
        for value_name in (
            "Wom1MmioMapStatus",
            "Wom1MmioSubviewStatus",
            "Wom1MmioUnmapStatus",
            "Wom1MmioSgxStartLow",
            "Wom1MmioSgxStartHigh",
            "Wom1MmioSgxLength",
            "Wom1MmioAscOffset",
            "Wom1MmioAscLength",
        ):
            self.assertIn(value_name, diagnostics)
        self.assertIn("defined(APPLE_AGX_G2_MMIO_QUALIFICATION)", diagnostics)
        self.assertNotIn("READ_REGISTER", diagnostics)
        self.assertNotIn("WRITE_REGISTER", diagnostics)
        self.assertNotIn("MmMapIoSpace", diagnostics)

        map_call = adapter.index("AppleAgxQualifyMmioMapping")
        mapped_receipt = adapter.index("AppleAgxMmioMapped", map_call)
        subview_receipt = adapter.index("AppleAgxMmioSubviewValidated",
                                        mapped_receipt)
        unmap_call = adapter.index("AppleAgxReleaseMmioMapping", subview_receipt)
        unmapped_receipt = adapter.index("AppleAgxMmioUnmapped", unmap_call)
        self.assertLess(map_call, mapped_receipt)
        self.assertLess(mapped_receipt, subview_receipt)
        self.assertLess(subview_receipt, unmap_call)
        self.assertLess(unmap_call, unmapped_receipt)

    def test_all_qualification_profiles_share_lifecycle_diagnostics(self):
        header = self.read("include/apple_agx_driver.h")
        driver = self.read("src/driver.c")
        adapter = self.read("src/adapter.c")
        diagnostics = self.read("src/driver_diagnostics.c")

        self.assertIn("APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", header)
        self.assertIn("defined(APPLE_AGX_G2_POWER_QUALIFICATION)", header)
        self.assertIn("defined(APPLE_AGX_G2_MMIO_QUALIFICATION)", header)
        self.assertIn("defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)", header)
        self.assertIn("defined(APPLE_AGX_G2_FIRMWARE_QUALIFICATION)", header)
        self.assertIn(
            "#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS", driver
        )
        self.assertGreaterEqual(
            adapter.count(
                "#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS"
            ),
            11,
        )
        self.assertIn(
            "#ifdef APPLE_AGX_G2_QUALIFICATION_DIAGNOSTICS",
            diagnostics,
        )
        self.assertIn("#ifdef APPLE_AGX_G2_POWER_QUALIFICATION", adapter)
        self.assertIn("AppleAgxQualifyPowerBroker", adapter)
        self.assertIn("#ifdef APPLE_AGX_G2_MMIO_QUALIFICATION", adapter)
        self.assertIn("AppleAgxQualifyMmioMapping", adapter)

    def test_lifecycle_qualification_is_diagnostics_only(self):
        header = self.read("include/apple_agx_driver.h")
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()

        self.assertIn("AppleAgxLifecycleQualification", project)
        self.assertIn("APPLE_AGX_G2_LIFECYCLE_QUALIFICATION=1", project)
        self.assertIn("[switch]$LifecycleQualification", build)
        self.assertIn(
            "/p:AppleAgxLifecycleQualification=$lifecycleQualificationValue",
            build,
        )
        self.assertIn("name: lifecycle-qualification", workflow)
        self.assertIn("lifecycle_qualification: true", workflow)
        self.assertIn("AppleAgx-ARM64-LifecycleQualification", workflow)
        self.assertIn(
            "/p:AppleAgxLifecycleQualification=${{ matrix.lifecycle_qualification }}",
            workflow,
        )
        self.assertIn("defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)", header)
        self.assertNotIn(
            "#if defined(APPLE_AGX_G2_LIFECYCLE_QUALIFICATION)",
            self.read("src/adapter.c"),
        )

    def test_power_qualification_is_opt_in_bounded_and_always_unmapped(self):
        adapter = self.read("src/adapter.c")
        power = self.read("src/power.c")
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")

        self.assertIn("#ifdef APPLE_AGX_G2_POWER_QUALIFICATION", adapter)
        self.assertIn("AppleAgxQualifyPowerBroker", adapter)
        self.assertIn("AppleAgxPowerQualification", project)
        self.assertIn("APPLE_AGX_G2_POWER_QUALIFICATION=1", project)
        self.assertIn("[switch]$PowerQualification", build)
        self.assertIn(
            "/p:AppleAgxPowerQualification=$powerQualificationValue", build
        )

        self.assertIn("DxgkCbMapMemory", power)
        self.assertIn("DxgkCbUnmapMemory", power)
        self.assertIn("AppleAgxPowerQualify", power)
        self.assertIn("J313_AGX_G2_POWER_BROKER_SIZE", power)
        self.assertNotIn("J313_AGX_G2_SGX_MMIO_BASE", power)
        self.assertNotIn("MmMapIoSpace", power)
        self.assertLess(power.index("DxgkCbMapMemory"),
                        power.index("AppleAgxPowerQualify"))
        self.assertLess(power.index("AppleAgxPowerQualify"),
                        power.rindex("DxgkCbUnmapMemory"))

    def test_power_qualification_records_fail_closed_start_boundaries(self):
        adapter = self.read("src/adapter.c")
        diagnostics_path = WINDOWS / "src" / "diagnostics.c"
        self.assertTrue(diagnostics_path.exists())
        diagnostics = diagnostics_path.read_text()
        project = self.read("AppleAgx.vcxproj")

        self.assertIn("AppleAgxLogStartStage", diagnostics)
        self.assertIn("IoAllocateErrorLogEntry", diagnostics)
        self.assertIn("IoWriteErrorLogEntry", diagnostics)
        self.assertIn("APPLE_AGX_START_LOG_BASE", diagnostics)
        self.assertNotIn("ZwSetValueKey", diagnostics)
        self.assertNotIn("MmMapIoSpace", diagnostics)
        for stage in (
            "AppleAgxStartEntered",
            "AppleAgxStartDeviceInformation",
            "AppleAgxStartResourcesValidated",
            "AppleAgxStartStateValidated",
            "AppleAgxStartBrokerAddress",
            "AppleAgxStartBrokerTransaction",
            "AppleAgxStartFailClosed",
        ):
            self.assertIn(stage, adapter)
        self.assertIn("src\\diagnostics.c", project)

    def test_project_is_arm64_wdm_and_packages_inf(self):
        project = self.read("AppleAgx.vcxproj")
        self.assertIn("Debug|ARM64", project)
        self.assertIn("Release|ARM64", project)
        self.assertIn("WindowsKernelModeDriver10.0", project)
        self.assertIn("<DriverType>WDM</DriverType>", project)
        self.assertIn("AppleAgx.inf", project)
        self.assertIn("apple_agx_state.c", project)
        self.assertIn("j313_agx_g2.generated.h", project)

    def test_lifecycle_qualification_uses_fail_closed_paging_without_uat(self):
        project = self.read("AppleAgx.vcxproj")
        fail_closed = self.read("src/fail_closed.c")

        self.assertIn(
            '<ClCompile Include="src\\paging_windows.c" '
            'Condition="\'$(AppleAgxLifecycleQualification)\'!=\'true\'" />',
            project,
        )
        self.assertIn("#ifdef APPLE_AGX_G2_LIFECYCLE_QUALIFICATION", fail_closed)
        self.assertIn(
            "APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiBuildPagingBuffer", fail_closed
        )

    def test_project_compiles_firmware_core_without_reaching_it_from_ddi(self):
        project = self.read("AppleAgx.vcxproj")
        adapter = self.read("src/adapter.c")
        driver = self.read("src/driver.c")

        for source in (
            r"..\shared\src\apple_agx_rtkit.c",
            r"..\shared\src\apple_agx_device_control.c",
            r"..\shared\src\apple_agx_firmware.c",
            r"..\shared\src\apple_agx_firmware_provider.c",
            r"..\shared\src\apple_agx_platform_composer.c",
        ):
            self.assertIn(source, project)
        for header in (
            r"..\shared\include\apple_agx_rtkit.h",
            r"..\shared\include\apple_agx_device_control.h",
            r"..\shared\include\apple_agx_firmware.h",
            r"..\shared\include\apple_agx_firmware_provider.h",
            r"..\shared\include\apple_agx_platform_composer.h",
        ):
            self.assertIn(header, project)

        for ddi_source in (adapter, driver):
            self.assertNotIn("AppleAgxFirmwareStart", ddi_source)
            self.assertNotIn("AppleAgxFirmwareRollback", ddi_source)
        self.assertIn("return STATUS_NOT_SUPPORTED", adapter)

    def test_firmware_transport_is_separate_compile_only_profile(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        transport = self.read("src/firmware_transport.c")
        adapter = self.read("src/adapter.c")
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()

        self.assertIn("AppleAgxFirmwareQualification", project)
        self.assertIn("APPLE_AGX_G2_FIRMWARE_QUALIFICATION=1", project)
        self.assertIn(r"src\firmware_transport.c", project)
        self.assertIn(r"..\shared\src\apple_agx_asc_transport.c", project)
        self.assertIn(r"..\shared\include\apple_agx_asc_transport.h", project)
        self.assertIn("APPLE_AGX_WINDOWS_ASC_TRANSPORT", header)
        self.assertIn("AppleAgxFirmwareTransportInitialize", header)
        self.assertIn("READ_REGISTER_ULONG", transport)
        self.assertIn("READ_REGISTER_ULONG64", transport)
        self.assertIn("WRITE_REGISTER_ULONG", transport)
        self.assertIn("WRITE_REGISTER_ULONG64", transport)
        self.assertIn("KeDelayExecutionThread", transport)
        self.assertIn("J313_AGX_G2_ASC_MMIO_SIZE", transport)
        self.assertNotIn("AppleAgxFirmwareStart", adapter)
        self.assertIn("[switch]$FirmwareQualification", build)
        self.assertIn(
            "/p:AppleAgxFirmwareQualification=$firmwareQualificationValue", build
        )
        self.assertIn("name: firmware-qualification", workflow)
        self.assertIn("firmware_qualification: true", workflow)
        self.assertIn("AppleAgx-ARM64-FirmwareQualification", workflow)
        self.assertIn(
            "/p:AppleAgxFirmwareQualification=${{ matrix.firmware_qualification }}",
            workflow,
        )

    def test_firmware_qualification_reads_only_asc_cpu_status_and_unmaps(self):
        adapter = self.read("src/adapter.c")
        header = self.read("include/apple_agx_driver.h")
        mmio = self.read("src/mmio.c")
        transport = self.read("src/firmware_transport.c")
        diagnostics = self.read("src/driver_diagnostics.c")

        # The transport and mapping constructors are also the production
        # backend primitives.  The qualification transaction remains guarded
        # in StartDevice, but the reusable implementation must compile in the
        # normal full-driver package.
        self.assertIn("#include \"apple_agx_asc_transport.h\"", header)
        self.assertIn("AppleAgxQualifyMmioMapping", header)
        self.assertNotIn("#if defined(APPLE_AGX_G2_MMIO_QUALIFICATION)", mmio)
        self.assertIn("AppleAgxQualifyAscCpuStatus", header)
        self.assertIn("AppleAgxQualifyAscCpuStatus", transport)
        self.assertIn("AppleAgxAscReadCpuStatus", transport)
        self.assertIn("APPLE_AGX_ASC_U32 typedStatus", transport)
        self.assertIn("*CpuStatus = (ULONG)typedStatus", transport)
        self.assertIn("AppleAgxRecordAscCpuStatus", diagnostics)
        for name in ("Wom1AscCpuStatusReadStatus", "Wom1AscCpuStatus"):
            self.assertIn(name, diagnostics)

        start = adapter.index("#ifdef APPLE_AGX_G2_FIRMWARE_QUALIFICATION")
        end = adapter.index("#endif", start)
        qualification = adapter[start:end]
        for required in (
            "AppleAgxQualifyMmioMapping",
            "AppleAgxQualifyAscCpuStatus",
            "AppleAgxRecordAscCpuStatus",
            "AppleAgxReleaseMmioMapping",
        ):
            self.assertIn(required, qualification)
        self.assertLess(
            qualification.index("AppleAgxQualifyMmioMapping"),
            qualification.index("AppleAgxQualifyAscCpuStatus"),
        )
        self.assertLess(
            qualification.index("AppleAgxQualifyAscCpuStatus"),
            qualification.index("AppleAgxReleaseMmioMapping"),
        )
        for forbidden in (
            "AppleAgxAscSetRun",
            "AppleAgxAscSend",
            "AppleAgxAscReceive",
            "AppleAgxFirmwareStart",
            "WRITE_REGISTER",
            "AppleAgxQualifyPowerBroker",
        ):
            self.assertNotIn(forbidden, qualification)

    def test_rtkit_ready_stop_is_a_separate_opt_in_profile(self):
        project = self.read("AppleAgx.vcxproj")
        header = self.read("include/apple_agx_driver.h")
        transport = self.read("src/firmware_transport.c")
        adapter = self.read("src/adapter.c")
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()

        self.assertIn("AppleAgxRtkitQualification", project)
        self.assertIn("APPLE_AGX_G2_RTKIT_QUALIFICATION=1", project)
        self.assertIn("AppleAgxQualifyRtkitReadyStop", header)
        self.assertIn("AppleAgxRtkitSessionBoot", transport)
        self.assertIn("AppleAgxRtkitSessionStop", transport)
        mmio_declarations = header[
            header.rfind("#if", 0, header.index("AppleAgxQualifyMmioMapping")):
            header.index("AppleAgxReleaseMmioMapping")
        ]
        self.assertIn("APPLE_AGX_G2_RTKIT_QUALIFICATION", mmio_declarations)
        self.assertIn("#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION", adapter)
        start = adapter.index("#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION")
        end = adapter.index("#endif", start)
        qualification = adapter[start:end]
        for required in (
            "AppleAgxQualifyMmioMapping",
            "AppleAgxPowerSessionBegin",
            "AppleAgxQualifyRtkitReadyStop",
            "AppleAgxPowerSessionEnd",
            "AppleAgxReleaseMmioMapping",
        ):
            self.assertIn(required, qualification)
        for forbidden in (
            "AppleAgxWindowsMemoryInitialize",
            "AppleAgxWindowsUatPublicationInitialize",
            "AppleAgxFirmwareStart",
            "AppleAgxDdiSubmitCommand",
            "AppleAgxDdiPresent",
        ):
            self.assertNotIn(forbidden, qualification)
        self.assertIn("[switch]$RtkitQualification", build)
        self.assertIn("name: rtkit-qualification", workflow)
        self.assertIn("AppleAgx-ARM64-RtkitQualification", workflow)

    def test_rtkit_qualification_persists_exact_boot_and_stop_boundary(self):
        header = self.read("include/apple_agx_driver.h")
        transport = self.read("src/firmware_transport.c")
        adapter = self.read("src/adapter.c")
        diagnostics = self.read("src/driver_diagnostics.c")

        self.assertIn("APPLE_AGX_RTKIT_QUALIFICATION_RESULT", header)
        self.assertIn("AppleAgxRecordRtkitQualification", header)
        self.assertIn("APPLE_AGX_RTKIT_QUALIFICATION_RESULT *Result", header)
        self.assertIn("Result->BootStatus", transport)
        self.assertIn("Result->StopStatus", transport)
        self.assertIn("Result->BootPhase", transport)
        self.assertIn("Result->BootFlags", transport)
        self.assertIn("APPLE_AGX_RTKIT_BOOT_FLAG_CPU_READY", transport)
        self.assertIn("Result->NegotiatedVersion", transport)
        self.assertIn("Result->FinalCpuStatusReadStatus", transport)
        self.assertIn("Result->FinalCpuStatus", transport)
        for field in (
            "MailboxSnapshotFlags",
            "InboxControlBeforeInit",
            "InboxControlAfterInit",
            "InboxControlAtFailure",
            "OutboxControlAtFailure",
        ):
            self.assertIn(field, header)
            self.assertIn(f"Result->{field}", transport)
        self.assertIn("AppleAgxRecordRtkitQualification", adapter)
        self.assertIn("rtkitAttempted = TRUE", adapter)
        self.assertIn("if (rtkitAttempted)", adapter)
        for name in (
            "Wom1RtkitBootStatus",
            "Wom1RtkitStopStatus",
            "Wom1RtkitBootPhase",
            "Wom1RtkitBootFlags",
            "Wom1RtkitNegotiatedVersion",
            "Wom1RtkitFinalCpuStatusReadStatus",
            "Wom1RtkitFinalCpuStatus",
            "Wom1RtkitMailboxSnapshotFlags",
            "Wom1RtkitInboxControlBeforeInit",
            "Wom1RtkitInboxControlAfterInit",
            "Wom1RtkitInboxControlAtFailure",
            "Wom1RtkitOutboxControlAtFailure",
        ):
            self.assertIn(name, diagnostics)

        start = adapter.index("#ifdef APPLE_AGX_G2_RTKIT_QUALIFICATION")
        end = adapter.index("#endif", start)
        qualification = adapter[start:end]
        self.assertEqual(qualification.count("AppleAgxQualifyRtkitReadyStop"), 1)
        self.assertNotIn("AppleAgxAscSetRun", qualification)
        self.assertNotIn("WRITE_REGISTER", qualification)
        powered_start = adapter.index(
            "#ifdef APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION"
        )
        powered_end = adapter.index("#endif", powered_start)
        self.assertNotIn("rtkitResult", adapter[powered_start:powered_end])
        self.assertNotIn("rtkitAttempted", adapter[powered_start:powered_end])

    def test_powered_status_qualification_brackets_one_read_and_cleans_up(self):
        adapter = self.read("src/adapter.c")
        header = self.read("include/apple_agx_driver.h")
        power = self.read("src/power.c")
        diagnostics = self.read("src/driver_diagnostics.c")
        project = self.read("AppleAgx.vcxproj")
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()

        self.assertIn("APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION", header)
        self.assertIn("AppleAgxPoweredStatusQualification", project)
        self.assertIn("[switch]$PoweredStatusQualification", build)
        self.assertIn("name: powered-status-qualification", workflow)
        self.assertIn("AppleAgx-ARM64-PoweredStatusQualification", workflow)
        self.assertIn("AppleAgxPowerSessionBegin", power)
        self.assertIn("AppleAgxPowerSessionEnd", power)
        self.assertIn("AppleAgxPowerAcquire", power)
        self.assertIn("AppleAgxPowerRelease", power)
        self.assertIn("AppleAgxRecordPowerSession", header)
        self.assertIn("AppleAgxRecordPowerSession", diagnostics)
        for name in (
            "Wom1PowerAcquireStatus",
            "Wom1PowerReleaseStatus",
        ):
            self.assertIn(name, diagnostics)
        start = adapter.index("#ifdef APPLE_AGX_G2_POWERED_STATUS_QUALIFICATION")
        end = adapter.index("#endif", start)
        qualification = adapter[start:end]
        self.assertEqual(
            qualification.count("PHYSICAL_ADDRESS powerBrokerAddress = {0};"),
            1,
        )
        for required in (
            "AppleAgxQualifyMmioMapping",
            "AppleAgxPowerSessionBegin",
            "AppleAgxRecordPowerSession",
            "AppleAgxQualifyAscCpuStatus",
            "AppleAgxPowerSessionEnd",
            "AppleAgxReleaseMmioMapping",
        ):
            self.assertIn(required, qualification)
        self.assertLess(qualification.index("AppleAgxQualifyMmioMapping"),
                        qualification.index("AppleAgxPowerSessionBegin"))
        self.assertLess(qualification.index("AppleAgxPowerSessionBegin"),
                        qualification.index("AppleAgxRecordPowerSession"))
        self.assertLess(qualification.index("AppleAgxRecordPowerSession"),
                        qualification.index("AppleAgxQualifyAscCpuStatus"))
        self.assertLess(qualification.index("AppleAgxQualifyAscCpuStatus"),
                        qualification.index("AppleAgxPowerSessionEnd"))
        self.assertLess(qualification.index("AppleAgxPowerSessionEnd"),
                        qualification.index("AppleAgxReleaseMmioMapping"))
        self.assertEqual(qualification.count("AppleAgxRecordPowerSession"), 2)
        self.assertEqual(qualification.count("AppleAgxQualifyAscCpuStatus"), 1)
        for forbidden in (
            "AppleAgxAscSetRun",
            "AppleAgxAscSend",
            "AppleAgxAscReceive",
            "AppleAgxFirmwareStart",
            "AppleAgxDdiInterruptRoutine",
            "AppleAgxDdiCreateAllocation",
            "AppleAgxDdiSubmitCommand",
            "AppleAgxDdiRender",
            "AppleAgxDdiPresent",
        ):
            self.assertNotIn(forbidden, qualification)

    def test_power_release_failure_preserves_mapping_for_retry(self):
        power = self.read("src/power.c")
        start = power.index("NTSTATUS AppleAgxPowerSessionEnd(")
        body = power[start:]
        release = body.index("AppleAgxPowerRelease(&io)")
        powered_clear = body.index("Session->Powered = FALSE")
        unmap = body.rindex("DxgkCbUnmapMemory(")
        self.assertIn(
            "if (!AppleAgxPowerRelease(&io))\n      return STATUS_DEVICE_HARDWARE_ERROR;",
            body,
        )
        self.assertLess(release, powered_clear)
        self.assertLess(powered_clear, unmap)
        self.assertNotIn("releaseStatus", body[:unmap])

    def test_build_script_and_ci_run_code_analysis(self):
        build = self.read("scripts/build-driver.ps1")
        workflow = WORKFLOW.read_text()
        self.assertIn("AppleAgx.vcxproj", build)
        self.assertIn("/p:Platform=ARM64", build)
        self.assertIn("/p:RunCodeAnalysis=true", build)
        self.assertIn("AppleAgx.vcxproj", workflow)
        self.assertIn("/p:Platform=ARM64", workflow)
        self.assertIn("/p:RunCodeAnalysis=true", workflow)
        self.assertIn("AppleAgx-ARM64-Debug", workflow)

    def test_ci_publishes_separate_qualification_packages(self):
        workflow = WORKFLOW.read_text()
        self.assertIn("qualification: false", workflow)
        self.assertIn("qualification: true", workflow)
        self.assertGreaterEqual(workflow.count("mmio_qualification: false"), 2)
        self.assertIn("name: mmio-qualification", workflow)
        self.assertIn("mmio_qualification: true", workflow)
        self.assertIn("AppleAgx-ARM64-Debug", workflow)
        self.assertIn("AppleAgx-ARM64-PowerQualification", workflow)
        self.assertIn("AppleAgx-ARM64-MmioQualification", workflow)
        self.assertIn("AppleAgx-ARM64-LifecycleQualification", workflow)
        self.assertIn(
            "/p:AppleAgxPowerQualification=${{ matrix.qualification }}",
            workflow,
        )
        self.assertIn(
            "/p:AppleAgxMmioQualification=${{ matrix.mmio_qualification }}",
            workflow,
        )

    def test_ci_verifies_and_publishes_the_wdk_test_signature(self):
        workflow = WORKFLOW.read_text()
        self.assertIn("if: matrix.qualification", workflow)
        self.assertIn("timeout-minutes: 2", workflow)
        self.assertIn("Get-AuthenticodeSignature", workflow)
        self.assertIn("Get-PfxCertificate", workflow)
        self.assertIn("AppleAgx.cer", workflow)
        self.assertIn("AppleAgx-signature.json", workflow)
        self.assertIn("SignerCertificate.Thumbprint", workflow)
        self.assertNotIn("New-SelfSignedCertificate", workflow)
        self.assertNotIn("sign /fd SHA256", workflow)

    def test_stage_script_never_installs_or_restarts_the_device(self):
        stage = self.read("scripts/stage-driver.ps1")
        self.assertIn("pnputil /add-driver", stage)
        self.assertNotIn("/install", stage.lower())
        self.assertNotIn("/restart-device", stage.lower())
        self.assertNotIn("ACPI\\APPL0002", stage)

    def test_stage_rollback_removes_only_the_recorded_oem_inf(self):
        rollback = self.read("scripts/remove-staged-driver.ps1")
        self.assertIn("[Parameter(Mandatory=$true)][string]$PublishedName", rollback)
        self.assertIn("pnputil /delete-driver $PublishedName", rollback)
        self.assertNotIn("/uninstall", rollback.lower())
        self.assertNotIn("/force", rollback.lower())

    def test_lifecycle_cycle_is_hash_pinned_and_device_scoped(self):
        cycle = self.read("scripts/cycle-lifecycle-driver.ps1")
        for parameter in (
            "PackageRoot",
            "EvidenceRoot",
            "ExpectedSysSha256",
            "ExpectedInfSha256",
            "ExpectedCatSha256",
            "ExpectedSignerThumbprint",
        ):
            self.assertIn(parameter, cycle)
        self.assertIn("ACPI\\APPL0002\\0", cycle)
        self.assertIn("Get-FileHash", cycle)
        self.assertIn("Get-AuthenticodeSignature", cycle)
        self.assertIn("& pnputil", cycle)
        self.assertIn('@("/add-driver", $inf, "/install")', cycle)
        self.assertIn("259", cycle)
        self.assertIn("already the exact installed package", cycle)
        self.assertIn("/install", cycle.lower())
        self.assertEqual(cycle.count('@("/scan-devices")'), 1)
        self.assertNotIn('@("/restart-device", $deviceId)', cycle)
        clear_receipts = cycle.rindex("Clear-LifecycleReceipts")
        install_driver = cycle.index('@("/add-driver", $inf, "/install")')
        self.assertLess(clear_receipts, install_driver)
        self.assertIn("Wom1", cycle)
        self.assertIn("Event 129", cycle)
        self.assertIn("ConvertTo-Json", cycle)
        self.assertNotIn("/force", cycle.lower())


if __name__ == "__main__":
    unittest.main()
