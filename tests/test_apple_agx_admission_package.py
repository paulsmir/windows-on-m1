from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / "drivers" / "apple-agx" / "admission"
WORKFLOW = ROOT / ".github" / "workflows" / "apple-agx-wdk.yml"


class AppleAgxAdmissionPackageTests(unittest.TestCase):
    def read(self, relative):
        return (PACKAGE / relative).read_text()

    def test_separate_minimal_package_exists(self):
        for relative in (
            "AppleAgxAdmission.vcxproj",
            "AppleAgxAdmission.inf",
            "include/apple_agx_admission.h",
            "src/driver.c",
            "src/lifecycle.c",
        ):
            self.assertTrue((PACKAGE / relative).is_file(), relative)

    def test_project_contains_only_the_admission_layer(self):
        project = self.read("AppleAgxAdmission.vcxproj")
        sources = re.findall(r'<ClCompile Include="([^"]+)"', project)
        self.assertEqual(sources, [r"src\driver.c", r"src\lifecycle.c"])
        self.assertNotIn(r"..\shared", project)
        self.assertNotIn("AppleAgx.vcxproj", project)
        self.assertIn(
            "DXGKDDI_INTERFACE_VERSION=DXGKDDI_INTERFACE_VERSION_WDDM3_0",
            project,
        )
        self.assertIn("displib.lib", project)

    def test_inf_binds_only_appl0002_with_a_distinct_service(self):
        inf = self.read("AppleAgxAdmission.inf")
        self.assertIn("Class=Display", inf)
        self.assertIn("ACPI\\APPL0002", inf)
        self.assertIn("CatalogFile=AppleAgxAdmission.cat", inf)
        self.assertIn("AddService=AppleAgxAdmission", inf)
        self.assertIn("ServiceBinary=%12%\\AppleAgxAdmission.sys", inf)
        self.assertNotIn("AddService=AppleAgx,", inf)
        self.assertNotIn("PCI\\", inf)

    def test_driver_entry_uses_the_complete_display_only_admission_contract(self):
        driver = self.read("src/driver.c")
        self.assertIn(
            "C_ASSERT(sizeof(KMDDOD_INITIALIZATION_DATA) == 336)", driver
        )
        self.assertIn(
            "initialization.Version = DXGKDDI_INTERFACE_VERSION_WDDM3_0",
            driver,
        )
        expected = {
            "DxgkDdiAddDevice",
            "DxgkDdiStartDevice",
            "DxgkDdiStopDevice",
            "DxgkDdiRemoveDevice",
            "DxgkDdiDispatchIoRequest",
            "DxgkDdiInterruptRoutine",
            "DxgkDdiDpcRoutine",
            "DxgkDdiQueryChildRelations",
            "DxgkDdiQueryChildStatus",
            "DxgkDdiQueryDeviceDescriptor",
            "DxgkDdiSetPowerState",
            "DxgkDdiResetDevice",
            "DxgkDdiUnload",
            "DxgkDdiQueryAdapterInfo",
            "DxgkDdiSetPointerPosition",
            "DxgkDdiSetPointerShape",
            "DxgkDdiIsSupportedVidPn",
            "DxgkDdiRecommendFunctionalVidPn",
            "DxgkDdiEnumVidPnCofuncModality",
            "DxgkDdiSetVidPnSourceVisibility",
            "DxgkDdiCommitVidPn",
            "DxgkDdiUpdateActiveVidPnPresentPath",
            "DxgkDdiRecommendMonitorModes",
            "DxgkDdiQueryVidPnHWCapability",
            "DxgkDdiPresentDisplayOnly",
            "DxgkDdiStopDeviceAndReleasePostDisplayOwnership",
            "DxgkDdiSystemDisplayEnable",
            "DxgkDdiSystemDisplayWrite",
        }
        assigned = set(re.findall(r"initialization\.(DxgkDdi\w+)\s*=", driver))
        self.assertEqual(assigned, expected)
        self.assertRegex(driver, r"status\s*=\s*DxgkInitializeDisplayOnlyDriver\(")
        self.assertNotRegex(driver, r"status\s*=\s*DxgkInitialize\(")
        self.assertRegex(driver, r"return\s+status\s*;")

    def test_driver_entry_persists_pre_adddevice_boundary(self):
        driver = self.read("src/driver.c")
        header = self.read("include/apple_agx_admission.h")
        self.assertIn("AppleAgxAdmissionRecordDriverEntry", header)
        self.assertIn("Wom1AdmissionDriverEntryStage", driver)
        self.assertIn("Wom1AdmissionDxgkInitializeStatus", driver)
        self.assertIn("ZwFlushKey", self.read("src/lifecycle.c"))
        entry_receipt = driver.index("Wom1AdmissionDriverEntryStage")
        pending_receipt = driver.index("Wom1AdmissionDxgkInitializeStatus")
        initialize = driver.index("status = DxgkInitializeDisplayOnlyDriver")
        status_receipt = driver.rindex("Wom1AdmissionDxgkInitializeStatus")
        self.assertLess(entry_receipt, initialize)
        self.assertLess(pending_receipt, initialize)
        self.assertLess(initialize, status_receipt)

    def test_display_only_contract_callbacks_are_declared_and_fail_closed(self):
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/apple_agx_admission.h")
        callbacks = (
            "AppleAgxAdmissionQueryAdapterInfo",
            "AppleAgxAdmissionSetPointerPosition",
            "AppleAgxAdmissionSetPointerShape",
            "AppleAgxAdmissionIsSupportedVidPn",
            "AppleAgxAdmissionRecommendFunctionalVidPn",
            "AppleAgxAdmissionEnumVidPnCofuncModality",
            "AppleAgxAdmissionSetVidPnSourceVisibility",
            "AppleAgxAdmissionCommitVidPn",
            "AppleAgxAdmissionUpdateActiveVidPnPresentPath",
            "AppleAgxAdmissionRecommendMonitorModes",
            "AppleAgxAdmissionQueryVidPnHWCapability",
            "AppleAgxAdmissionPresentDisplayOnly",
            "AppleAgxAdmissionStopDeviceAndReleasePostDisplayOwnership",
            "AppleAgxAdmissionSystemDisplayEnable",
            "AppleAgxAdmissionSystemDisplayWrite",
        )
        for callback in callbacks:
            self.assertIn(callback, header)
            self.assertIn(callback, lifecycle)
        # EXP196 may map only the firmware-owned POST framebuffer. AGX MMIO
        # remains forbidden by the separate hardware-boundary test below.

    def test_adddevice_entry_is_flushed_to_the_service_key(self):
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/apple_agx_admission.h")
        self.assertIn("AppleAgxAdmissionRecordService", header)
        self.assertIn("Wom1AdmissionAddDeviceServiceStage", lifecycle)
        add_device = lifecycle.index("AppleAgxAdmissionAddDevice(")
        service_receipt = lifecycle.index(
            "Wom1AdmissionAddDeviceServiceStage", add_device
        )
        device_receipt = lifecycle.index("Wom1AdmissionAddDeviceStage", add_device)
        self.assertLess(service_receipt, device_receipt)
        service_helper = lifecycle.index("AppleAgxAdmissionRecordService(")
        flush = lifecycle.index("ZwFlushKey", service_helper)
        self.assertLess(service_helper, flush)

    def test_adddevice_service_receipt_is_monotonic_through_success_return(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionAddDevice(")
        end = lifecycle.index("AppleAgxAdmissionStartDevice(", start)
        add_device = lifecycle[start:end]

        expected = (
            "WOM1_ADMISSION_ADDDEVICE_ENTERED",
            "WOM1_ADMISSION_ADDDEVICE_VALIDATED",
            "WOM1_ADMISSION_ADDDEVICE_DEVICE_RECEIPT_RETURNED",
            "WOM1_ADMISSION_ADDDEVICE_ALLOCATED",
            "WOM1_ADMISSION_ADDDEVICE_SUCCESS_RECEIPT_RETURNED",
            "WOM1_ADMISSION_ADDDEVICE_CONTEXT_PUBLISHED",
        )
        offsets = []
        for marker in expected:
            self.assertEqual(add_device.count(marker), 1, marker)
            offsets.append(add_device.index(marker))
        self.assertEqual(offsets, sorted(offsets))
        self.assertLess(offsets[-1], add_device.rindex("return STATUS_SUCCESS"))
        self.assertGreaterEqual(add_device.count("AppleAgxAdmissionRecordService("), 6)

    def test_startdevice_service_receipt_is_monotonic_through_minimal_success(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionStartDevice(")
        end = lifecycle.index("AppleAgxAdmissionStopDevice(", start)
        start_device = lifecycle[start:end]

        expected = (
            "WOM1_ADMISSION_STARTDEVICE_ENTERED",
            "WOM1_ADMISSION_STARTDEVICE_VALIDATED",
            "WOM1_ADMISSION_STARTDEVICE_CONTEXT_SAVED",
            "WOM1_ADMISSION_STARTDEVICE_DEVICE_INFO_QUERIED",
            "WOM1_ADMISSION_STARTDEVICE_OUTPUTS_INITIALIZED",
            "WOM1_ADMISSION_STARTDEVICE_DEVICE_RECEIPT_RETURNED",
            "WOM1_ADMISSION_STARTDEVICE_SUCCESS_RETURN",
        )
        offsets = []
        for marker in expected:
            self.assertEqual(start_device.count(marker), 1, marker)
            offsets.append(start_device.index(marker))
        self.assertEqual(offsets, sorted(offsets))
        self.assertLess(offsets[-1], start_device.rindex("return STATUS_SUCCESS"))
        self.assertGreaterEqual(
            start_device.count("AppleAgxAdmissionRecordService("), 7
        )

    def test_required_admission_callbacks_are_present_and_gpu_interrupt_is_inert(self):
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/apple_agx_admission.h")
        for callback in (
            "AppleAgxAdmissionInterruptRoutine",
            "AppleAgxAdmissionDpcRoutine",
            "AppleAgxAdmissionQueryChildRelations",
            "AppleAgxAdmissionQueryChildStatus",
            "AppleAgxAdmissionQueryDeviceDescriptor",
            "AppleAgxAdmissionSetPowerState",
            "AppleAgxAdmissionResetDevice",
        ):
            self.assertIn(callback, header)
            self.assertIn(callback, lifecycle)
        self.assertRegex(
            lifecycle,
            r"AppleAgxAdmissionInterruptRoutine[\s\S]*?return FALSE;",
        )

    def test_startdevice_exposes_one_source_and_one_child_without_gpu_access(self):
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/apple_agx_admission.h")
        self.assertIn("IoOpenDeviceRegistryKey", lifecycle)
        self.assertIn("ZwSetValueKey", lifecycle)
        self.assertIn("Wom1AdmissionAddDeviceStage", lifecycle)
        self.assertIn("Wom1AdmissionStartDeviceStage", lifecycle)
        self.assertIn("Wom1AdmissionStartDeviceStatus", lifecycle)
        self.assertIn("DXGK_START_INFO StartInfo", header)
        self.assertIn("DXGKRNL_INTERFACE DxgkInterface", header)
        self.assertIn("DXGK_DEVICE_INFO DeviceInfo", header)
        self.assertIn("BOOLEAN Started", header)
        self.assertIn("RtlCopyMemory(&context->StartInfo", lifecycle)
        self.assertIn("RtlCopyMemory(&context->DxgkInterface", lifecycle)
        self.assertIn("DxgkCbGetDeviceInformation", lifecycle)
        self.assertIn("*NumberOfVideoPresentSources = 1", lifecycle)
        self.assertIn("*NumberOfChildren = 1", lifecycle)
        self.assertIn("context->Started = TRUE", lifecycle)
        self.assertIn("return STATUS_SUCCESS", lifecycle)

    def test_first_post_start_callbacks_have_durable_entry_and_exit_receipts(self):
        lifecycle = self.read("src/lifecycle.c")
        callbacks = (
            (
                "AppleAgxAdmissionQueryChildRelations(",
                "Wom1AdmissionQueryChildRelationsStage",
                "Wom1AdmissionQueryChildRelationsStatus",
            ),
            (
                "AppleAgxAdmissionQueryChildStatus(",
                "Wom1AdmissionQueryChildStatusStage",
                "Wom1AdmissionQueryChildStatusStatus",
            ),
            (
                "AppleAgxAdmissionQueryDeviceDescriptor(",
                "Wom1AdmissionQueryDeviceDescriptorStage",
                "Wom1AdmissionQueryDeviceDescriptorStatus",
            ),
            (
                "AppleAgxAdmissionSetPowerState(",
                "Wom1AdmissionSetPowerStateStage",
                "Wom1AdmissionSetPowerStateStatus",
            ),
            (
                "AppleAgxAdmissionQueryAdapterInfo(",
                "Wom1AdmissionQueryAdapterInfoStage",
                "Wom1AdmissionQueryAdapterInfoStatus",
            ),
        )
        for index, (callback, stage, status) in enumerate(callbacks):
            start = lifecycle.index(callback)
            if index + 1 < len(callbacks):
                end = lifecycle.index(callbacks[index + 1][0], start)
            else:
                end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
            body = lifecycle[start:end]
            self.assertEqual(body.count(stage), 2, callback)
            self.assertEqual(body.count(status), 2, callback)
            self.assertIn("STATUS_PENDING", body)

    def test_query_child_relations_describes_one_internal_video_output(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryChildRelations(")
        end = lifecycle.index("AppleAgxAdmissionQueryChildStatus(", start)
        query = lifecycle[start:end]

        self.assertIn("2 * sizeof(DXGK_CHILD_DESCRIPTOR)", query)
        self.assertIn("RtlZeroMemory(ChildRelations, ChildRelationsSize)", query)
        self.assertIn("ChildDeviceType = TypeVideoOutput", query)
        self.assertIn("ChildCapabilities.HpdAwareness", query)
        self.assertIn("HpdAwarenessInterruptible", query)
        self.assertIn("InterfaceTechnology", query)
        self.assertIn("D3DKMDT_VOT_INTERNAL", query)
        self.assertIn("MonitorOrientationAwareness", query)
        self.assertIn("D3DKMDT_MOA_NONE", query)
        self.assertIn("SupportsSdtvModes", query)
        self.assertIn("FALSE", query)
        self.assertIn("ChildRelations[0].AcpiUid = 0", query)
        self.assertIn("ChildRelations[0].ChildUid = 0", query)

    def test_query_child_status_reports_only_measured_connection_state(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryChildStatus(")
        end = lifecycle.index("AppleAgxAdmissionQueryDeviceDescriptor(", start)
        query = lifecycle[start:end]

        self.assertIn("ChildStatus == NULL", query)
        self.assertIn("ChildStatus->ChildUid != 0", query)
        self.assertIn("case StatusConnection:", query)
        self.assertIn("ChildStatus->HotPlug.Connected = TRUE", query)
        self.assertIn("status = STATUS_SUCCESS", query)
        self.assertIn("default:", query)
        self.assertIn("status = STATUS_NOT_SUPPORTED", query)

    def test_query_device_descriptor_reports_no_edid_with_specific_status(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryDeviceDescriptor(")
        end = lifecycle.index("AppleAgxAdmissionSetPowerState(", start)
        query = lifecycle[start:end]

        self.assertIn("DeviceDescriptor == NULL", query)
        self.assertIn("ChildUid != 0", query)
        self.assertIn("STATUS_INVALID_PARAMETER", query)
        self.assertIn("STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED", query)

    def test_query_adapter_info_reports_the_kmdod_runtime_model(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertIn("DXGKQAITYPE_DRIVERCAPS", query)
        self.assertIn("sizeof(DXGK_DRIVERCAPS)", query)
        self.assertIn("RtlZeroMemory(driverCaps, sizeof(*driverCaps))", query)
        # DxgkInitializeDisplayOnlyDriver is the WDDM 1.2 display-only model.
        # The source is still compiled against the pinned WDDM 3.0 headers;
        # this field describes the runtime driver model, not the WDK ABI.
        self.assertIn("driverCaps->WDDMVersion = DXGKDDI_WDDMv1_2", query)
        self.assertIn("driverCaps->HighestAcceptableAddress.QuadPart = -1", query)
        self.assertIn("driverCaps->SupportNonVGA = TRUE", query)
        self.assertIn("driverCaps->SupportSmoothRotation = TRUE", query)
        self.assertIn("DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION", query)
        self.assertIn("sizeof(DXGK_DISPLAY_DRIVERCAPS_EXTENSION)", query)
        self.assertIn(
            "RtlZeroMemory(displayCaps, QueryAdapterInfo->OutputDataSize)", query
        )
        self.assertIn("displayCaps->VirtualModeSupport = 1", query)
        self.assertIn("STATUS_BUFFER_TOO_SMALL", query)
        self.assertIn("STATUS_INVALID_PARAMETER", query)
        self.assertIn("STATUS_NOT_SUPPORTED", query)

    def test_query_adapter_info_records_exact_request_type_and_size(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertEqual(query.count("Wom1AdmissionQueryAdapterInfoType"), 1)
        self.assertEqual(
            query.count("Wom1AdmissionQueryAdapterInfoOutputDataSize"), 1
        )
        self.assertIn("(ULONG)QueryAdapterInfo->Type", query)
        self.assertIn("(NTSTATUS)QueryAdapterInfo->OutputDataSize", query)
        self.assertLess(
            query.index("Wom1AdmissionQueryAdapterInfoType"),
            query.index("switch (QueryAdapterInfo->Type)"),
        )

    def test_query_adapter_info_reports_arm64_only_capability(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertIn("case DXGKQAITYPE_64BITONLYCAPS:", query)
        self.assertIn("sizeof(DXGK_64_BIT_ONLY_CAPS)", query)
        self.assertIn("DXGK_64_BIT_ONLY_CAPS *only64Caps", query)
        self.assertIn("RtlZeroMemory(only64Caps, sizeof(*only64Caps))", query)
        self.assertIn("only64Caps->SupportsOnly64Bit = 1", query)
        self.assertIn("status = STATUS_SUCCESS", query)

    def test_query_adapter_info_reports_t8103_dart_physical_visibility(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertIn("case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:", query)
        self.assertIn("sizeof(DXGK_PHYSICAL_MEMORY_CAPS)", query)
        self.assertIn("DXGK_PHYSICAL_MEMORY_CAPS *physicalMemoryCaps", query)
        self.assertIn(
            "RtlZeroMemory(physicalMemoryCaps, sizeof(*physicalMemoryCaps))", query
        )
        self.assertIn(
            "physicalMemoryCaps->HighestVisibleAddress.QuadPart = 0xFFFFFFFFFFLL",
            query,
        )
        self.assertIn("status = STATUS_SUCCESS", query)

    def test_query_adapter_info_truthfully_reports_no_windows_iommu_callbacks(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertIn("case DXGKQAITYPE_IOMMU_CAPS:", query)
        self.assertIn("sizeof(DXGK_IOMMU_CAPS)", query)
        self.assertIn("DXGK_IOMMU_CAPS *iommuCaps", query)
        self.assertIn("RtlZeroMemory(iommuCaps, sizeof(*iommuCaps))", query)
        self.assertIn("iommuCaps->Value = 0", query)
        self.assertIn("status = STATUS_SUCCESS", query)

    def test_query_adapter_info_preserves_exp188_displayid_behavior(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionQueryAdapterInfo(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerPosition(", start)
        query = lifecycle[start:end]

        self.assertIn("case DXGKQAITYPE_DISPLAYID_DESCRIPTOR:", query)
        display_id = query[query.index("case DXGKQAITYPE_DISPLAYID_DESCRIPTOR:") :]
        display_id = display_id[: display_id.index("default:")]
        self.assertIn("DXGK_QUERYDISPLAYIDOUT", display_id)
        self.assertIn("displayId->Length = 0", display_id)
        self.assertIn("displayId->pDescriptor = NULL", display_id)
        self.assertIn("status = STATUS_SUCCESS", display_id)

    def test_is_supported_vidpn_validates_the_single_path_kmdod_topology(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionIsSupportedVidPn(")
        end = lifecycle.index("AppleAgxAdmissionRecommendFunctionalVidPn(", start)
        query = lifecycle[start:end]

        self.assertIn("Wom1AdmissionIsSupportedVidPnStage", query)
        self.assertIn("Wom1AdmissionIsSupportedVidPnStatus", query)
        self.assertIn("Wom1AdmissionIsSupportedVidPnResult", query)
        self.assertIn("hDesiredVidPn == 0", query)
        self.assertIn("DxgkCbQueryVidPnInterface", query)
        self.assertIn("DXGK_VIDPN_INTERFACE_VERSION_V1", query)
        self.assertIn("pfnGetTopology", query)
        self.assertIn("pfnGetNumPathsFromSource", query)
        self.assertIn("STATUS_GRAPHICS_SOURCE_NOT_IN_TOPOLOGY", query)
        self.assertIn("numberOfPaths > 1", query)
        self.assertIn("IsSupportedVidPn->IsVidPnSupported = TRUE", query)
        self.assertIn("STATUS_PENDING", query)
        self.assertIn("IsSupportedVidPn->IsVidPnSupported", query)

    def test_recommend_monitor_modes_records_entry_and_exit_receipts(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionRecommendMonitorModes(")
        end = lifecycle.index("AppleAgxAdmissionQueryVidPnHWCapability(", start)
        query = lifecycle[start:end]

        self.assertEqual(query.count("Wom1AdmissionRecommendMonitorModesStage"), 2)
        self.assertEqual(query.count("Wom1AdmissionRecommendMonitorModesStatus"), 2)
        self.assertIn("STATUS_PENDING", query)
        self.assertIn("AppleAgxAdmissionRecordService", query)

    def test_recommend_monitor_modes_adds_the_post_owned_native_mode(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionRecommendMonitorModes(")
        end = lifecycle.index("AppleAgxAdmissionQueryVidPnHWCapability(", start)
        query = lifecycle[start:end]

        self.assertIn("APPLE_AGX_ADMISSION_CONTEXT *context", query)
        self.assertIn("pfnCreateNewModeInfo", query)
        self.assertIn("context->PostDisplayInfo.Width", query)
        self.assertIn("context->PostDisplayInfo.Height", query)
        self.assertIn("D3DKMDT_MCO_DRIVER", query)
        self.assertIn("D3DKMDT_MP_PREFERRED", query)
        self.assertIn("D3DKMDT_CB_SRGB", query)
        self.assertIn("D3DDDI_VSSLO_PROGRESSIVE", query)
        self.assertIn("pfnAddMode", query)
        self.assertIn("STATUS_GRAPHICS_MODE_ALREADY_IN_MODESET", query)
        self.assertIn("pfnReleaseModeInfo", query)
        self.assertNotIn("STATUS_NOT_SUPPORTED", query)

    def test_enum_vidpn_cofunc_modality_records_entry_and_exit_receipts(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionEnumVidPnCofuncModality(")
        end = lifecycle.index("AppleAgxAdmissionSetVidPnSourceVisibility(", start)
        query = lifecycle[start:end]

        self.assertEqual(query.count("Wom1AdmissionEnumCofuncStage"), 2)
        self.assertEqual(query.count("Wom1AdmissionEnumCofuncStatus"), 2)
        self.assertIn("STATUS_PENDING", query)
        self.assertIn("AppleAgxAdmissionRecordService", query)

    def test_enum_vidpn_cofunc_modality_builds_one_native_kmdod_path(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionEnumVidPnCofuncModality(")
        end = lifecycle.index("AppleAgxAdmissionSetVidPnSourceVisibility(", start)
        query = lifecycle[start:end]

        self.assertIn("DxgkCbQueryVidPnInterface", query)
        self.assertIn("pfnGetTopology", query)
        self.assertIn("pfnAcquireFirstPathInfo", query)
        self.assertIn("pfnAcquireSourceModeSet", query)
        self.assertIn("pfnAcquirePinnedModeInfo", query)
        self.assertIn("pfnCreateNewSourceModeSet", query)
        self.assertIn("pfnAssignSourceModeSet", query)
        self.assertIn("pfnAcquireTargetModeSet", query)
        self.assertIn("pfnCreateNewTargetModeSet", query)
        self.assertIn("pfnAssignTargetModeSet", query)
        self.assertIn("context->PostDisplayInfo.Width", query)
        self.assertIn("context->PostDisplayInfo.Height", query)
        self.assertIn("context->PostDisplayInfo.Pitch", query)
        self.assertIn("D3DDDIFMT_A8R8G8B8", query)
        self.assertIn("D3DKMDT_CB_SCRGB", query)
        self.assertIn("D3DKMDT_PVAM_DIRECT", query)
        self.assertIn("pfnUpdatePathSupportInfo", query)
        self.assertIn("pfnReleasePathInfo", query)
        self.assertNotIn("NTSTATUS status = STATUS_NOT_SUPPORTED", query)

    def test_enum_vidpn_target_mode_preserves_vidpn_manager_generated_id(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionEnumVidPnCofuncModality(")
        end = lifecycle.index("AppleAgxAdmissionSetVidPnSourceVisibility(", start)
        query = lifecycle[start:end]
        create = query.index("targetSetInterface->pfnCreateNewModeInfo")
        add = query.index("targetSetInterface->pfnAddMode", create)
        target_mode_population = query[create:add]

        # pfnCreateNewModeInfo assigns targetMode->Id. Clearing the entire
        # returned object violates the VidPn target-mode contract before AddMode.
        self.assertNotIn(
            "RtlZeroMemory(targetMode, sizeof(*targetMode))",
            target_mode_population,
        )

    def test_commit_vidpn_validates_and_commits_the_one_source_topology(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionCommitVidPn(")
        end = lifecycle.index(
            "AppleAgxAdmissionUpdateActiveVidPnPresentPath(", start
        )
        query = lifecycle[start:end]

        self.assertIn("CommitVidPn->AffectedVidPnSourceId != 0", query)
        self.assertIn("CommitVidPn->Flags.PathPoweredOff", query)
        self.assertIn("DxgkCbQueryVidPnInterface", query)
        self.assertIn("pfnGetTopology", query)
        self.assertIn("pfnGetNumPathsFromSource", query)
        self.assertIn("pfnAcquireSourceModeSet", query)
        self.assertIn("pfnAcquirePinnedModeInfo", query)
        self.assertIn("D3DKMDT_RMT_GRAPHICS", query)
        self.assertIn("pfnAcquireFirstPathInfo", query)
        self.assertIn("pfnReleasePathInfo", query)
        self.assertIn("pfnReleaseModeInfo", query)
        self.assertIn("pfnReleaseSourceModeSet", query)
        self.assertIn("Wom1AdmissionCommitVidPnWidth", query)
        self.assertIn("Wom1AdmissionCommitVidPnHeight", query)
        self.assertNotIn("NTSTATUS status = STATUS_NOT_SUPPORTED", query)

    def test_source_visibility_updates_the_bounded_display_state(self):
        header = self.read("include/apple_agx_admission.h")
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionSetVidPnSourceVisibility(")
        end = lifecycle.index("AppleAgxAdmissionCommitVidPn(", start)
        query = lifecycle[start:end]

        self.assertIn("BOOLEAN SourceVisible", header)
        self.assertIn("SetVidPnSourceVisibility != NULL", query)
        self.assertIn("D3DDDI_ID_ALL", query)
        self.assertIn("VidPnSourceId == 0", query)
        self.assertIn("context->SourceVisible", query)
        self.assertIn("SetVidPnSourceVisibility->Visible", query)
        self.assertIn("status = STATUS_SUCCESS", query)
        self.assertNotIn("NTSTATUS status = STATUS_NOT_SUPPORTED", query)

    def test_present_display_only_maps_post_framebuffer_and_blits_synchronously(self):
        header = self.read("include/apple_agx_admission.h")
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionPresentDisplayOnly(")
        end = lifecycle.index(
            "AppleAgxAdmissionStopDeviceAndReleasePostDisplayOwnership(", start
        )
        present = lifecycle[start:end]

        self.assertIn("PVOID FrameBuffer", header)
        self.assertIn("ULONG FrameBufferLength", header)
        self.assertIn("AppleAgxAdmissionMapPostFrameBuffer(context)", lifecycle)
        self.assertIn("MmMapIoSpaceEx", lifecycle)
        self.assertIn("MmUnmapIoSpace", lifecycle)
        self.assertIn("PresentDisplayOnly->VidPnSourceId != 0", present)
        self.assertIn("PresentDisplayOnly->BytesPerPixel != 4", present)
        self.assertIn("PresentDisplayOnly->NumMoves", present)
        self.assertIn("PresentDisplayOnly->pMoves", present)
        self.assertIn("PresentDisplayOnly->NumDirtyRects", present)
        self.assertIn("PresentDisplayOnly->pDirtyRect", present)
        self.assertIn("IoAllocateMdl", present)
        self.assertIn("MmProbeAndLockPages", present)
        self.assertIn("MmGetSystemAddressForMdlSafe", present)
        self.assertIn("MmUnlockPages", present)
        self.assertIn("AppleAgxAdmissionCopyPresentRect", present)
        copy_start = lifecycle.index("AppleAgxAdmissionCopyPresentRect(")
        copy_end = lifecycle.index("AppleAgxAdmissionRecordDriverEntry(", copy_start)
        copy_helper = lifecycle[copy_start:copy_end]
        self.assertIn("RtlCopyMemory", copy_helper)
        self.assertLess(
            present.index("PresentDisplayOnly->NumMoves"),
            present.index("PresentDisplayOnly->NumDirtyRects"),
        )
        self.assertIn("status = STATUS_SUCCESS", present)
        self.assertNotIn("NTSTATUS status = STATUS_NOT_SUPPORTED", present)

    def test_pointer_position_accepts_the_kmdod_hidden_pointer_contract(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionSetPointerPosition(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerShape(", start)
        pointer = lifecycle[start:end]

        self.assertIn("APPLE_AGX_ADMISSION_CONTEXT *context", pointer)
        self.assertIn("SetPointerPosition != NULL", pointer)
        self.assertIn("SetPointerPosition->VidPnSourceId == 0", pointer)
        self.assertIn("SetPointerPosition->Flags.Visible", pointer)
        self.assertIn("Wom1AdmissionSetPointerPositionSourceId", pointer)
        self.assertIn("Wom1AdmissionSetPointerPositionVisible", pointer)
        self.assertIn("status = STATUS_SUCCESS", pointer)
        self.assertIn("status = STATUS_NOT_SUPPORTED", pointer)
        self.assertLess(
            pointer.index("!SetPointerPosition->Flags.Visible"),
            pointer.index("status = STATUS_SUCCESS"),
        )

    def test_pointer_position_persists_durable_device_receipts(self):
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionSetPointerPosition(")
        end = lifecycle.index("AppleAgxAdmissionSetPointerShape(", start)
        pointer = lifecycle[start:end]

        device_receipts = re.findall(
            r"AppleAgxAdmissionRecord\(\s*context->PhysicalDeviceObject,",
            pointer,
        )
        self.assertGreaterEqual(len(device_receipts), 3)
        self.assertIn("Wom1AdmissionSetPointerPositionSourceId", pointer)
        self.assertIn("Wom1AdmissionSetPointerPositionVisible", pointer)
        self.assertIn("Wom1AdmissionSetPointerPositionStage", pointer)
        self.assertIn("Wom1AdmissionSetPointerPositionStatus", pointer)

    def test_remaining_display_callbacks_have_receipt_matrix(self):
        lifecycle = self.read("src/lifecycle.c")
        receipt_names = (
            "SetPointerPosition",
            "SetPointerShape",
            "RecommendFunctionalVidPn",
            "SetVidPnSourceVisibility",
            "CommitVidPn",
            "UpdateActiveVidPnPresentPath",
            "QueryVidPnHWCapability",
            "PresentDisplayOnly",
            "StopAndReleasePostDisplay",
            "SystemDisplayEnable",
            "SystemDisplayWrite",
        )
        for name in receipt_names:
            stage = f"Wom1Admission{name}Stage"
            status = f"Wom1Admission{name}Status"
            expected_count = 4 if name == "SetPointerPosition" else 2
            self.assertEqual(lifecycle.count(stage), expected_count, stage)
            self.assertEqual(lifecycle.count(status), expected_count, status)

    def test_start_device_acquires_and_validates_post_display_ownership(self):
        header = self.read("include/apple_agx_admission.h")
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("AppleAgxAdmissionStartDevice(")
        end = lifecycle.index("AppleAgxAdmissionStopDevice(", start)
        query = lifecycle[start:end]

        self.assertIn("DXGK_DISPLAY_INFORMATION PostDisplayInfo", header)
        self.assertIn("DxgkCbAcquirePostDisplayOwnership", query)
        self.assertIn("&context->PostDisplayInfo", query)
        self.assertIn("Wom1AdmissionPostDisplayOwnershipStatus", query)
        self.assertIn("context->PostDisplayInfo.Width == 0", query)
        self.assertIn("context->PostDisplayInfo.Height == 0", query)
        self.assertIn("status = STATUS_UNSUCCESSFUL", query)
        self.assertLess(
            query.index("DxgkCbAcquirePostDisplayOwnership"),
            query.index("*NumberOfVideoPresentSources = 1"),
        )

    def test_admission_layer_cannot_touch_agx_hardware(self):
        sources = self.read("src/driver.c") + self.read("src/lifecycle.c")
        forbidden = (
            "DxgkCbMapMemory",
            "READ_REGISTER",
            "WRITE_REGISTER",
            "RTKit",
            "UAT",
            "mailbox",
            "firmware",
            "DxgkDdiRender",
        )
        lowered = sources.lower()
        for token in forbidden:
            self.assertNotIn(token.lower(), lowered, token)

    def test_pinned_wdk_ci_builds_and_publishes_the_admission_package(self):
        workflow = WORKFLOW.read_text()
        self.assertIn("build-admission-arm64:", workflow)
        self.assertIn(
            r"msbuild drivers\apple-agx\admission\AppleAgxAdmission.vcxproj",
            workflow,
        )
        self.assertIn("AppleAgxAdmission-ARM64-Debug", workflow)
        self.assertIn(
            "drivers/apple-agx/admission/ARM64/Debug/**/*.sys", workflow
        )
        self.assertIn("RunCodeAnalysis=true", workflow)

    def test_admission_ci_verifies_and_publishes_signature_provenance(self):
        workflow = WORKFLOW.read_text()
        admission = workflow[workflow.index("  build-admission-arm64:") :]
        self.assertIn(
            "Verify WDK admission signature provenance",
            admission,
        )
        self.assertIn("AppleAgxAdmission-signature.json", admission)
        self.assertIn("Get-AuthenticodeSignature", admission)
        self.assertIn("Get-PfxCertificate", admission)
        self.assertIn("SignerCertificate.Thumbprint", admission)
        self.assertIn("certificate.Thumbprint", admission)
        self.assertIn("catalog_sha256", admission)
        self.assertIn("certificate_sha256", admission)
        self.assertIn("source_commit", admission)
        self.assertIn("github_run_id", admission)
        self.assertIn(
            "drivers/apple-agx/admission/ARM64/Debug/**/*-signature.json",
            admission,
        )


if __name__ == "__main__":
    unittest.main()
