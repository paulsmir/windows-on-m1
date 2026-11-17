from pathlib import Path
import re
import unittest


ROOT = Path(__file__).resolve().parents[1]
ADMISSION = ROOT / "drivers" / "apple-agx" / "render-admission"


class AppleAgxRenderAdmissionTests(unittest.TestCase):
    def read(self, relative):
        return (ADMISSION / relative).read_text()

    def test_is_a_separate_full_render_wddm3_driver(self):
        driver = self.read("src/driver.c")
        project = self.read("AppleAgxRenderAdmission.vcxproj")

        self.assertIn("DRIVER_INITIALIZATION_DATA", driver)
        self.assertIn("DxgkInitialize(", driver)
        self.assertIn("initialization.Version = ADMISSION_G1B_INTERFACE_VERSION", driver)
        self.assertIn("C_ASSERT(sizeof(DRIVER_INITIALIZATION_DATA) == 1296)",
                      driver)
        self.assertNotIn("KMDDOD_INITIALIZATION_DATA", driver)
        self.assertNotIn("DxgkInitializeDisplayOnlyDriver", driver)
        self.assertIn(
            "DXGKDDI_INTERFACE_VERSION=$(AppleAgxWddmInterface)",
            project,
        )

    def test_registers_exp214_plus_full_roskmd_display_contract(self):
        driver = self.read("src/driver.c")
        required = (
            "DxgkDdiAddDevice", "DxgkDdiStartDevice",
            "DxgkDdiStopDevice", "DxgkDdiRemoveDevice",
            "DxgkDdiQueryAdapterInfo", "DxgkDdiCreateDevice",
            "DxgkDdiCreateAllocation", "DxgkDdiBuildPagingBuffer",
            "DxgkDdiSubmitCommand", "DxgkDdiRender",
            "DxgkDdiPresent", "DxgkDdiCreateContext",
            "DxgkDdiSetPointerPosition", "DxgkDdiSetPointerShape",
            "DxgkDdiIsSupportedVidPn", "DxgkDdiRecommendFunctionalVidPn",
            "DxgkDdiEnumVidPnCofuncModality",
            "DxgkDdiSetVidPnSourceVisibility", "DxgkDdiCommitVidPn",
            "DxgkDdiUpdateActiveVidPnPresentPath",
            "DxgkDdiRecommendMonitorModes", "DxgkDdiQueryVidPnHWCapability",
            "DxgkDdiSetVidPnSourceAddress",
            "DxgkDdiStopDeviceAndReleasePostDisplayOwnership",
            "DxgkDdiInterruptRoutine", "DxgkDdiDpcRoutine",
            "DxgkDdiControlInterrupt", "DxgkDdiSetPalette",
            "DxgkDdiGetScanLine",
        )
        for callback in required:
            self.assertIn(f"initialization.{callback} =", driver)

        for callback in (
            "DxgkDdiPresentDisplayOnly", "DxgkDdiSystemDisplayEnable",
            "DxgkDdiSystemDisplayWrite",
        ):
            self.assertNotIn(f"initialization.{callback} =", driver)

    def test_palette_scanline_fail_closed_and_present_accepts_exact_mmio_flip(self):
        display = self.read("src/display.c")
        callbacks = self.read("src/callbacks.c")
        header = self.read("include/render_admission.h")

        self.assertIn("DXGKDDI_SETPALETTE AdmissionDdiSetPalette", header)
        self.assertIn("DXGKDDI_GETSCANLINE AdmissionDdiGetScanLine", header)
        for name in ("AdmissionDdiSetPalette", "AdmissionDdiGetScanLine"):
            self.assertIn(name, display)
        scanline = display[display.index("AdmissionDdiGetScanLine("):]
        self.assertIn("RtlZeroMemory", scanline)
        self.assertIn("STATUS_NOT_SUPPORTED", scanline)
        self.assertIn("Interlocked", scanline)
        present = callbacks[
            callbacks.index("AdmissionDdiPresent("):
            callbacks.index("AdmissionDdiEscape(")
        ]
        self.assertIn("Present->pDmaBuffer != NULL", present)
        self.assertIn("(Present->Flags.Value & ~0x8u) != 0x4u", present)
        self.assertIn("ADMISSION_OPEN_ALLOCATION_MAGIC", present)
        # rc110 (EXP2049): any broker format on a linear scanout-capable
        # allocation; the PRESENT carries the primary's own format
        self.assertIn("ScanoutCapable", present)
        self.assertIn("AdmissionScanoutFormatSupported(adapter,", present)
        self.assertNotIn("description->Format != (UINT)adapter->CommittedFormat", present)
        self.assertIn("return STATUS_SUCCESS", present)

    def test_render_core_legacy_callback_group_is_complete_but_inert(self):
        driver = self.read("src/driver.c")
        callbacks = self.read("src/callbacks.c")
        header = self.read("include/render_admission.h")
        lifecycle = self.read("src/lifecycle.c")

        # Current dxgkrnl's ADAPTER_RENDER::CreateRenderCore rejects a mixed
        # default/vendor legacy group before it creates the render adapter.
        # Register the whole indivisible group without advertising overlays or
        # capture support; unsupported entry points stay fail-closed.
        names = (
            "StopCapture",
            "CreateOverlay",
            "UpdateOverlay",
            "FlipOverlay",
            "DestroyOverlay",
        )
        for name in names:
            self.assertIn(
                f"initialization.DxgkDdi{name} = AdmissionDdi{name}", driver
            )
            self.assertIn(f"AdmissionDdi{name}", header)
            self.assertIn(f"AdmissionDdi{name}", callbacks)

        fail2 = callbacks[callbacks.index("#define FAIL2"):
                          callbacks.index("AdmissionDdiNotifyAcpiEvent")]
        self.assertIn("return STATUS_NOT_SUPPORTED", fail2)
        for name in ("CreateOverlay", "UpdateOverlay", "FlipOverlay"):
            self.assertIn(f"FAIL2(AdmissionDdi{name}", callbacks)
        destroy = callbacks[callbacks.index("AdmissionDdiDestroyOverlay"):
                            callbacks.index("AdmissionDdiEscape(")]
        self.assertIn("return STATUS_NOT_SUPPORTED", destroy)

        # S2: MPO is advertised only inside the Wom1MpoTwoPlanes-effective
        # block; the legacy overlay group stays fail-closed regardless.
        gate = "if (AdmissionScanoutMpoEffective(context)) {"
        self.assertEqual(lifecycle.count("SupportMultiPlaneOverlay = TRUE"), 1)
        self.assertLess(lifecycle.index(gate),
                        lifecycle.index("SupportMultiPlaneOverlay = TRUE"))
        self.assertLess(lifecycle.index("SupportMultiPlaneOverlay = TRUE"),
                        lifecycle.index("}", lifecycle.index(gate)))
        self.assertNotIn("SupportOverlay", lifecycle)

    def test_post_start_admission_trace_is_receipt_only_and_bounded(self):
        driver = self.read("src/driver.c")
        receipts = self.read("src/receipts.c")
        lifecycle = self.read("src/lifecycle.c")
        display = self.read("src/display.c")
        header = self.read("include/render_admission.h")

        for name in (
            "Wom1Type1Receipt", "Wom1DisplayCapsReceipt",
            "Wom1WddmDeviceCapsReceipt",
            "Wom1DisplayDdiReceipt",
        ):
            self.assertIn(name, receipts)
            expected_count = 2 if name == "Wom1DisplayDdiReceipt" else 1
            self.assertEqual(receipts.count(name), expected_count)
        for split_field in (
            "Wom1Type1Status", "Wom1Type1Size", "Wom1Type1Caps",
            "Wom1Type16Status", "Wom1Type16Size", "Wom1Type16Caps",
            "Wom1DisplayDdiId", "Wom1DisplayDdiPhase",
            "Wom1DisplayDdiStatus", "Wom1DisplayDdiTime",
        ):
            self.assertNotIn(split_field, receipts)
        self.assertIn("DXGK_DRIVERCAPS Caps", receipts)
        self.assertIn("DXGK_WDDMDEVICECAPS Caps", receipts)
        self.assertIn("DXGK_DISPLAY_DRIVERCAPS_EXTENSION Caps", receipts)
        self.assertIn("sizeof(receipt.Caps)", receipts)
        display_caps = receipts[
            receipts.index("DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION"):
            receipts.index("DXGKQAITYPE_WDDMDEVICECAPS",
                           receipts.index("DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION"))
        ]
        self.assertIn("ADMISSION_DISPLAY_CAPS_RECEIPT", display_caps)
        self.assertIn("Wom1DisplayCapsReceipt", display_caps)
        self.assertIn("CapturedBytes", receipts)
        self.assertIn("QueryAdapterInfo->pOutputData", lifecycle)
        self.assertIn("AdmissionRecordDisplayDdi", header)
        for ddi_id in (
            "AdmissionDisplayDdiQueryChildRelations",
            "AdmissionDisplayDdiQueryChildStatus",
            "AdmissionDisplayDdiQueryDeviceDescriptor",
        ):
            self.assertIn(
                f"AdmissionRecordDisplayDdi(context->PhysicalDeviceObject, {ddi_id}",
                " ".join(display.split()),
            )
        for name in (
            "IsSupportedVidPn", "RecommendFunctionalVidPn",
            "EnumVidPnCofuncModality", "SetVidPnSourceVisibility",
            "CommitVidPn", "UpdateActiveVidPnPresentPath",
            "RecommendMonitorModes", "QueryVidPnHWCapability",
        ):
            self.assertIn(
                f"initialization.DxgkDdi{name} = AdmissionTraceDdi{name}",
                " ".join(driver.split()),
            )
            self.assertIn(f"AdmissionTraceDdi{name}", header)
            self.assertIn(f"AdmissionTraceDdi{name}", display)
        self.assertIn(
            "initialization.DxgkDdiSetVidPnSourceAddress =\n"
            "      AdmissionDdiSetVidPnSourceAddress",
            driver,
        )
        self.assertNotIn("AdmissionTraceDdiSetVidPnSourceAddress", driver)
        self.assertNotIn("MmMapIoSpace", receipts)
        self.assertNotIn("WRITE_REGISTER", receipts)

    def test_start_is_natural_hardware_inert_render_admission(self):
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/render_admission.h")

        for token in (
            "DXGK_START_INFO StartInfo",
            "DXGKRNL_INTERFACE Interface",
            "DXGK_DEVICE_INFO DeviceInformation",
            "DXGK_DISPLAY_INFORMATION PostDisplayInformation",
            "BOOLEAN Started",
            "BOOLEAN DisplayActive",
            "BOOLEAN SourceVisible",
            "ULONG CommittedWidth",
            "ULONG CommittedHeight",
            "ULONG CommittedStride",
        ):
            self.assertIn(token, header)

        # TBX-S2a: counts from the display-target table; 1 and 1 unless
        # Wom1ExternalDisplays and broker instances (display_targets_test).
        self.assertIn(
            "AdmissionDisplayTargetsStart(context, NumberOfVideoPresentSources, NumberOfChildren)",
            lifecycle)
        self.assertIn("DxgkCbGetDeviceInformation", lifecycle)
        self.assertIn("DxgkCbAcquirePostDisplayOwnership", lifecycle)
        self.assertIn("AppleAgxPostDisplayRoute(", lifecycle)
        self.assertIn("AppleAgxPostDisplayGeometryRejected", lifecycle)
        self.assertIn("APPLE_AGX_SCANOUT_J313_WIDTH", lifecycle)
        self.assertIn("APPLE_AGX_SCANOUT_J313_HEIGHT", lifecycle)
        self.assertIn("APPLE_AGX_SCANOUT_J313_STRIDE", lifecycle)
        self.assertIn("AdmissionReceiptStartSucceeded", lifecycle)
        self.assertRegex(lifecycle, r"return\s+STATUS_SUCCESS\s*;")
        for forbidden in (
            "MmMapIoSpace", "WRITE_REGISTER", "READ_REGISTER",
            "RTKit", "UAT", "DxgkCbMapMemory",
            "DxgkCbNotifyInterrupt",
        ):
            self.assertNotIn(forbidden, lifecycle)

    def test_query_adapter_info_reports_truthful_wddm30_memory_caps(self):
        lifecycle = self.read("src/lifecycle.c")

        for query in (
            "DXGKQAITYPE_DRIVERCAPS",
            "DXGKQAITYPE_WDDMDEVICECAPS",
            "DXGKQAITYPE_PHYSICAL_MEMORY_CAPS",
            "DXGKQAITYPE_IOMMU_CAPS",
            "DXGKQAITYPE_64BITONLYCAPS",
            "DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION",
        ):
            self.assertIn(f"case {query}:", lifecycle)

        self.assertIn("HighestVisibleAddress.QuadPart = 0xFFFFFFFFFFLL", lifecycle)
        self.assertIn("iommuCaps->Value = 0", lifecycle)
        # EXP1225: follows the installed WOW64 UMD (test_apple_agx_wow64_support).
        self.assertIn("SupportsOnly64Bit = AdmissionWow64Only64Bit(", lifecycle)
        self.assertIn("AppleAgxWddmFeatureContractEvaluate", lifecycle)
        self.assertIn("featureOutput.PublishCapsMask == 0u", lifecycle)
        self.assertIn("caps->SupportNonVGA = TRUE", lifecycle)
        self.assertIn("caps->GpuEngineTopology.NbAsymetricProcessingNodes = 1u",
                      lifecycle)
        self.assertIn("caps->FlipCaps.FlipOnVSyncMmIo = 1u", lifecycle)
        self.assertIn("caps->SchedulingCaps.PreemptionAware = 1u", lifecycle)
        self.assertIn("caps->SchedulingCaps.MultiEngineAware = 1u", lifecycle)
        self.assertNotIn("SupportSoftwareDeviceBitmaps", lifecycle)
        self.assertNotIn("MapAperture2Supported = 1", lifecycle)

    def test_query_adapter_info_cases_check_output_size_before_writing(self):
        # B1: an out-of-bounds write into the dxgkrnl output buffer. Every
        # case that writes through pOutputData must compare OutputDataSize
        # with the struct size before the first write.
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("NTSTATUS AdmissionDdiQueryAdapterInfo(")
        body = lifecycle[start:lifecycle.index("  default:\n", start)]
        cases = re.split(r"\n  case (DXGKQAITYPE_[A-Z0-9_]+):", body)[1:]
        names = cases[0::2]
        for required in ("DXGKQAITYPE_ADAPTERPERFDATA_CAPS",
                         "DXGKQAITYPE_DIRTYBITTRACKINGCAPS"):
            self.assertIn(required, names)
        for name, block in zip(cases[0::2], cases[1::2]):
            write = re.search(r"RtlZeroMemory\(|->[A-Za-z0-9_.]+ =(?!=)", block)
            if write is None or "pOutputData" not in block:
                continue
            check = block.find("OutputDataSize")
            self.assertNotEqual(check, -1, name)
            self.assertLess(check, write.start(), name)
        dirty = lifecycle.index("case DXGKQAITYPE_DIRTYBITTRACKINGCAPS:")
        self.assertIn("DXGKDDI_INTERFACE_VERSION >= DXGKDDI_INTERFACE_VERSION_WDDM3_2",
                      lifecycle[dirty - 400:dirty])
        self.assertIn("dirtyCaps->Value = 0u", lifecycle)
        self.assertIn("RtlZeroMemory(perfCaps, sizeof(*perfCaps))", lifecycle)

    def test_query_adapter_info_returns_only_statuses_dxgkrnl_accepts(self):
        # B0: dxgkrnl 10.0.26100.9974 DXGADAPTER::DdiQueryAdapterInfo+0x1b8
        # accepts SUCCESS, NOT_IMPLEMENTED, INVALID_PARAMETER, NO_MEMORY;
        # any other status is logged as an invalid NTSTATUS on every call.
        # INVALID_DEVICE_STATE is pending a per-case architect decision.
        lifecycle = self.read("src/lifecycle.c")
        start = lifecycle.index("NTSTATUS AdmissionDdiQueryAdapterInfo(")
        end = lifecycle.index("AdmissionRecordQuery(context->PhysicalDeviceObject", start)
        body = lifecycle[start:end]
        accepted = {"STATUS_SUCCESS", "STATUS_NOT_IMPLEMENTED",
                    "STATUS_INVALID_PARAMETER", "STATUS_NO_MEMORY"}
        pending = {"STATUS_INVALID_DEVICE_STATE"}
        used = set(re.findall(r"(?:status = |return )(STATUS_[A-Z_]+)", body))
        self.assertEqual(set(), used - accepted - pending)
        self.assertIn("default:\n    status = STATUS_NOT_IMPLEMENTED;", body)

    def test_fixed_panel_child_monitor_pointer_and_visibility_contract(self):
        display = self.read("src/display.c")
        lifecycle = self.read("src/lifecycle.c")

        for callback in (
            "AdmissionDdiQueryChildRelations",
            "AdmissionDdiQueryChildStatus",
            "AdmissionDdiQueryDeviceDescriptor",
            "AdmissionDdiRecommendMonitorModes",
            "AdmissionDdiQueryVidPnHWCapability",
            "AdmissionDdiSetPointerPosition",
            "AdmissionDdiSetPointerShape",
            "AdmissionDdiSetVidPnSourceVisibility",
        ):
            self.assertIn(callback, display)

        self.assertNotIn("AdmissionDdiQueryChildRelations", lifecycle)
        # TBX-S2a: the child DDIs consult the display-target table; child 0
        # keeps the fixed-panel descriptor, and the table's default (switch
        # off, one broker instance) is one child (display_targets_test).
        targets = self.read("src/display_targets_windows.c")
        table = self.read("src/display_targets.c")
        self.assertIn("ChildRelationsSize < (context->DisplayTargets.Count + 1u) *", display)
        self.assertIn("AdmissionDisplayTargetsChildRelations(", display)
        self.assertIn("AdmissionDisplayTargetsChildStatus(", display)
        self.assertIn("AdmissionDisplayTargetsDescriptor(", display)
        self.assertIn("ChildDeviceType = TypeVideoOutput", targets)
        self.assertIn("HpdAwarenessInterruptible", targets)
        self.assertIn("D3DKMDT_VOT_INTERNAL", targets)
        self.assertIn("StatusConnection", targets)
        self.assertIn("HotPlug.Connected =", targets)
        self.assertIn("STATUS_GRAPHICS_CHILD_DESCRIPTOR_NOT_SUPPORTED", targets)
        self.assertIn("Targets->Count = 1u;", table)
        self.assertIn("Targets->Target[0].Connected = 1u;", table)
        # Native signal geometry/frequencies are exercised by the production
        # helper test in test_apple_agx_render_timing.py.
        self.assertIn("D3DKMDT_MP_PREFERRED", display)
        self.assertIn("RtlZeroMemory(&VidPnHWCaps->VidPnHWCaps", display)
        self.assertIn("!SetPointerPosition->Flags.Visible", display)
        self.assertIn("SetVidPnSourceVisibility->Visible", display)

        for forbidden in (
            "Zw", "IoOpenDeviceRegistryKey", "READ_REGISTER",
            "WRITE_REGISTER", "RTKit", "UAT", "DxgkCbNotifyInterrupt",
            "KeWait", "KeDelay", "ExAllocate",
        ):
            self.assertNotIn(forbidden, display)

    def test_one_path_vidpn_state_machine_is_complete_and_hardware_inert(self):
        display = self.read("src/display.c")

        for callback in (
            "AdmissionDdiIsSupportedVidPn",
            "AdmissionDdiRecommendFunctionalVidPn",
            "AdmissionDdiEnumVidPnCofuncModality",
            "AdmissionDdiCommitVidPn",
            "AdmissionDdiUpdateActiveVidPnPresentPath",
        ):
            self.assertIn(callback, display)

        for operation in (
            "DxgkCbQueryVidPnInterface",
            "pfnGetTopology",
            "pfnAcquireFirstPathInfo",
            "pfnAcquireNextPathInfo",
            "pfnReleasePathInfo",
            "pfnCreateNewSourceModeSet",
            "pfnCreateNewTargetModeSet",
            "pfnAssignSourceModeSet",
            "pfnAssignTargetModeSet",
            "pfnAcquirePinnedModeInfo",
            "pfnUpdatePathSupportInfo",
        ):
            self.assertIn(operation, display)

        self.assertIn("hDesiredVidPn == 0", display)
        self.assertIn("VidPnSourceId != 0", display)
        self.assertIn("VidPnTargetId != 0", display)
        self.assertIn("D3DKMDT_RMT_GRAPHICS", display)
        self.assertIn("D3DDDIFMT_A8R8G8B8", display)
        # D3D-FS1: the A8B8G8R8 source mode exists only behind the RGBA scanout capability
        self.assertIn("AdmissionScanoutFormatSupported(context, D3DDDIFMT_A8B8G8R8)", display)
        # EXP1884: the VidPN manager gives every new source/target mode a
        # unique Id; zeroing a fresh mode duplicated Id 0 for the second
        # source mode (STATUS_GRAPHICS_MODE_ID_MUST_BE_UNIQUE) and the VidPN
        # was never committed. Every zeroed new mode keeps its Id.
        # rc106: every source mode (each offered size and format) is built
        # by the one AdmissionDisplayAddSourceMode helper.
        zeroed = re.findall(r"(\w+) = (\w+)->Id;\s*RtlZeroMemory\((\w+), sizeof\(\*\3\)\);\s*\3->Id = \1;", display)
        self.assertEqual(display.count("RtlZeroMemory(sourceMode, sizeof(*sourceMode));"), 1)
        self.assertEqual([z for z in zeroed if z[1] == z[2] == 'sourceMode'], [('sourceModeId', 'sourceMode', 'sourceMode')])
        self.assertEqual(display.count("pfnCreateNewModeInfo(SourceSet, &sourceMode)"), 1)
        self.assertNotIn("RtlZeroMemory(targetMode", display)
        self.assertIn("Format.Graphics.Stride = Stride", display)
        self.assertIn("AdmissionScanoutSourceModeAt(context, modeIndex", display)
        self.assertIn("D3DKMDT_VPPS_IDENTITY", display)
        self.assertIn("D3DKMDT_VPPR_IDENTITY", display)
        self.assertIn("STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN", display)

        for forbidden in (
            "MmMapIoSpace", "READ_REGISTER", "WRITE_REGISTER", "RTKit",
            "UAT", "AppleAgx", "DxgkCbNotifyInterrupt", "DxgkCbNotifyDpc",
        ):
            self.assertNotIn(forbidden, display)

    def test_primary_address_boundary_is_nonpaged_and_nonblocking(self):
        display = self.read("src/display.c")
        header = self.read("include/render_admission.h")
        start = display.index("AdmissionDdiSetVidPnSourceAddress(")
        end = display.index(
            "AdmissionDdiStopDeviceAndReleasePostDisplayOwnership(", start
        )
        source_address = display[start:end]

        self.assertIn("volatile LONG SourceAddressStage", header)
        self.assertIn("volatile LONG SourceAddressStatus", header)
        self.assertIn("InterlockedExchange", source_address)
        self.assertIn("SetVidPnSourceAddress->VidPnSourceId == 0", source_address)
        self.assertIn("AdmissionScanoutQueuePresent", source_address)
        for forbidden in (
            "AdmissionRecord", "Zw", "IoOpenDeviceRegistryKey", "ExAllocate",
            "KeWait", "KeDelay", "READ_REGISTER", "WRITE_REGISTER",
            "DxgkCbNotifyInterrupt", "DxgkCbNotifyDpc",
        ):
            self.assertNotIn(forbidden, source_address)

        release = display[end:]
        # PD-1c: the release delegates to the scanout owner, which builds the
        # answer (active target, cleared surface) and runs the shared stop path.
        self.assertIn("AdmissionScanoutReleasePostDisplay(context, TargetId, DisplayInfo)", release)
        scanout = self.read("src/post_display_windows.c")
        body = scanout[scanout.index("NTSTATUS AdmissionScanoutReleasePostDisplay("):]
        self.assertIn("AppleAgxBuildReleaseInfo(", body)
        self.assertLess(body.index("AdmissionStopFillBlack("),
                        body.index("AdmissionStopDeviceInternal(context, &event)"))

    def test_interrupt_admission_owns_only_synthetic_broker_status_and_ack(self):
        interrupt = self.read("src/interrupt.c")
        lifecycle = self.read("src/lifecycle.c")
        header = self.read("include/render_admission.h")
        project = self.read("AppleAgxRenderAdmission.vcxproj")

        self.assertIn('<ClCompile Include="src\\interrupt.c"', project)
        for token in (
            "BrokerBase", "InterruptReady", "InterruptIngressEnabled",
            "InterruptCount", "InterruptAckCount", "DpcCount",
        ):
            self.assertIn(token, header)
        self.assertIn("AdmissionInterruptStart", lifecycle)
        self.assertIn("AdmissionInterruptStop", lifecycle)
        self.assertIn("DxgkCbMapMemory", interrupt)
        self.assertIn("DxgkCbUnmapMemory", interrupt)
        self.assertIn("DxgkCbSynchronizeExecution", interrupt)
        self.assertIn("READ_REGISTER_ULONG", interrupt)
        self.assertIn("WRITE_REGISTER_ULONG", interrupt)
        self.assertIn("SCANOUT_IRQ_STATUS_OFFSET", interrupt)
        self.assertIn("SCANOUT_IRQ_ENABLE_OFFSET", interrupt)
        self.assertIn("SCANOUT_IRQ_MASK", interrupt)
        self.assertIn("MessageNumber != 0", interrupt)
        self.assertIn("DXGK_INTERRUPT_CRTC_VSYNC", interrupt)
        self.assertIn("STATUS_NOT_SUPPORTED", interrupt)
        self.assertIn(
            "AdmissionDdiInterruptRoutine(\n    PVOID MiniportDeviceContext",
            interrupt,
        )
        self.assertIn(
            "VOID AdmissionDdiDpcRoutine(\n    PVOID MiniportDeviceContext",
            interrupt,
        )
        self.assertNotIn(
            "_Use_decl_annotations_ VOID AdmissionDdiDpcRoutine", interrupt
        )

        isr_start = interrupt.index("AdmissionDdiInterruptRoutine(")
        dpc_start = interrupt.index("AdmissionDdiDpcRoutine(")
        isr = interrupt[isr_start:dpc_start]
        self.assertIn("return FALSE", isr)
        self.assertIn("return TRUE", isr)
        self.assertNotIn("DxgkCbQueueDpc", isr)
        for forbidden in (
            "AdmissionRecord", "Zw", "IoOpenDeviceRegistryKey", "ExAllocate",
            "KeWait", "KeDelay", "DbgPrint", "RTKit", "UAT",
        ):
            self.assertNotIn(forbidden, isr)

    def test_package_binds_exactly_appl0002_and_is_removable(self):
        inf = self.read("AppleAgxRenderAdmission.inf")

        self.assertIn("Class=Display", inf)
        self.assertIn("ACPI\\APPL0002", inf)
        self.assertIn("AddService=AppleAgxAdmission", inf)
        self.assertIn("StartType=3", inf)
        self.assertIn("CatalogFile=AppleAgxRenderAdmission.cat", inf)
        self.assertNotIn("PCI\\CC_03", inf)

    def test_package_contains_a_loadable_fail_closed_umd_contract(self):
        inf = self.read("AppleAgxRenderAdmission.inf")
        project = self.read("umd/AppleAgxRenderAdmissionUmd.vcxproj")
        source = self.read("umd/src/umd.c")
        exports = self.read("umd/AppleAgxRenderAdmissionUmd.def")

        self.assertIn("UserModeDriverName", inf)
        self.assertIn("AppleAgxRenderAdmissionUmd.dll", inf)
        self.assertIn("CopyFiles=Admission.KmdCopyFiles,Admission.UmdCopyFiles", inf)
        self.assertIn("Admission.UmdCopyFiles=11", inf)
        self.assertIn("<ConfigurationType>DynamicLibrary</ConfigurationType>", project)
        self.assertIn("OpenAdapter10_2", exports)
        self.assertIn("D3D10DDIARG_OPENADAPTER", source)
        self.assertIn("return E_NOTIMPL", source)

    def test_package_registers_the_wow64_opengl_icd(self):
        # EXP1155: a name mismatch between the registry value and the copied
        # file makes Microsoft's opengl32.dll fall back to GDI Generic silently.
        import re
        inf = self.read("AppleAgxRenderAdmission.inf")
        project = self.read("AppleAgxRenderAdmission.vcxproj")
        build = self.read("scripts/build-driver.ps1")

        name = re.search(r"^HKR,,OpenGLDriverNameWow,%REG_SZ%,%13%\\(\S+)$", inf, re.M).group(1)
        self.assertEqual(name, "AppleAgxOpenGL32.dll")
        section = re.search(r"^\[Admission\.WowIcdCopyFiles\]\n(\S+)$", inf, re.M).group(1)
        self.assertEqual(section, name)
        self.assertIn("Admission.WowIcdCopyFiles=13", inf)
        self.assertIn("CopyFiles=Admission.KmdCopyFiles,Admission.UmdCopyFiles,Admission.WowIcdCopyFiles", inf)
        self.assertIn(name + "=1", inf)
        self.assertIn("HKR,,OpenGLVersionWow,%REG_DWORD%,1", inf)
        # EXP1194: bit 1 -- no runtime glFinish before the ICD's swap-buffers.
        self.assertIn("HKR,,OpenGLFlagsWow,%REG_DWORD%,3", inf)
        self.assertIn("REG_SZ=0x00000000", inf)
        self.assertIn("REG_DWORD=0x00010001", inf)
        # dxgkrnl reads Version/Flags(+Wow) only with the native name (EXP1160).
        self.assertIn("HKR,,OpenGLDriverName,%REG_SZ%,%13%\\AppleAgxOpenGL64.dll", inf)
        self.assertIn("HKR,,OpenGLVersion,%REG_DWORD%,1", inf)
        self.assertIn("HKR,,OpenGLFlags,%REG_DWORD%,3", inf)
        self.assertNotIn("AppleAgxOpenGL64.dll=1", inf)
        self.assertIn('<FilesToPackage Include="%s" />' % name, project)
        self.assertIn('(Join-Path $root "%s")' % name, build)
        self.assertIn("0x14c", build)

    def test_wow64_umd_is_registered_and_copied(self):
        import re
        # EXP1222: opengl32's PresentBuffers needs a D3D11 device in the 32-bit
        # caller; the WOW64 UMD it loads must be the file the INF copies (a name
        # drift is ERROR_MOD_NOT_FOUND again).
        inf = self.read("AppleAgxRenderAdmission.inf").replace("\r\n", "\n")
        names = re.search(r"^HKR,,UserModeDriverNameWow,%REG_MULTI_SZ%,(.+)$", inf, re.M).group(1).split(",")
        # Microsoft's contract: a file name, the file in %systemroot%\SysWOW64
        # (EXP1223: a driver-store path was not loaded).
        # EXP1889 D3D9_DEFAULT: slot 0 (the D3D9 UMD) is dxgkrnl's "<>" marker
        # for "no D3D9 driver", so d3d9.dll runs D3D9 devices through
        # D3D9On12; the UMD has no OpenAdapter (D3D9 DDI) export.
        self.assertEqual(names, ['"<>"'] + ["AppleAgxRenderAdmissionUmd32.dll"] * 3)
        native = re.search(r"^HKR,,UserModeDriverName,%REG_MULTI_SZ%,(.+)$", inf, re.M).group(1).split(",")
        self.assertEqual(native, ['"<>"'] + ["AppleAgxRenderAdmissionUmd.dll"] * 3)
        exports = self.read("umd/AppleAgxRenderAdmissionUmd.def").split()
        self.assertNotIn("OpenAdapter", exports)
        section = re.search(r"^\[Admission\.WowUmdCopyFiles\]\n(\S+)$", inf, re.M).group(1)
        self.assertEqual(section.split(",")[0], "AppleAgxRenderAdmissionUmd32.dll")
        self.assertIn("Admission.WowUmdCopyFiles=10,SysWOW64", inf)
        self.assertIn(",Admission.WowUmdCopyFiles\n", inf)
        self.assertIn("AppleAgxRenderAdmissionUmd32.dll=1", inf)
        repack = self.read("scripts/repackage-driver.ps1")
        self.assertIn("AppleAgxRenderAdmissionUmd32.dll", repack)
        project = self.read("AppleAgxRenderAdmission.vcxproj")
        build = self.read("scripts/build-driver.ps1")
        self.assertIn('<FilesToPackage Include="AppleAgxRenderAdmissionUmd32.dll" />', project)
        self.assertIn('(Join-Path $root "AppleAgxRenderAdmissionUmd32.dll")', build)
        self.assertIn("WowUmd is not an x86 PE image", build)

    def test_repackage_keeps_the_driver_version_of_the_kmd(self):
        # EXP1156-EXP1159: restamping DriverVer over binaries built for another
        # version makes dxgkrnl fail DpiAddDevice with 0xC0000182 (Code 31).
        import re
        script = self.read("scripts/repackage-driver.ps1")
        params = script[script.index("param("):script.index("\n)\n")]
        self.assertNotRegex(params, r"(?i)\$(Version|DriverVer|PackageBuild)\b")
        self.assertIn("[Diagnostics.FileVersionInfo]::GetVersionInfo($sys)", script)
        self.assertRegex(script, r"stampinf\.exe\" .*-v \$version ")
        self.assertTrue(script.rstrip().endswith(
            "& (Join-Path $PSScriptRoot 'verify-package-version.ps1') -PackageDirectory $Out"))

    def test_project_links_only_admission_and_selected_provider_sources(self):
        project = self.read("AppleAgxRenderAdmission.vcxproj")

        for source in (
            "src\\driver.c", "src\\lifecycle.c", "src\\callbacks.c",
            "src\\receipts.c", "src\\display.c",
        ):
            self.assertIn(f'<ClCompile Include="{source}"', project)
        self.assertIn(
            r'..\shared\src\apple_agx_wddm_feature_contract.c', project
        )
        for provider in (
            "apple_agx_backend_runtime.c",
            "apple_agx_g13_queue_provider.c",
            "apple_agx_platform_provider.c",
        ):
            self.assertIn(provider, project)
        for forbidden in (
            "m1n1", "render_job", r"..\windows\src",
        ):
            self.assertNotIn(forbidden.lower(), project.lower())

    def test_advertised_node_has_truthful_3d_metadata(self):
        lifecycle = self.read("src/lifecycle.c")
        callbacks = self.read("src/callbacks.c")
        header = self.read("include/render_admission.h")

        self.assertIn("APPLE_AGX_WDDM_READY_WDDM3_IDENTITY", lifecycle)
        self.assertIn("APPLE_AGX_WDDM_READY_DEVICE_CONTEXT", lifecycle)
        paging = self.read("src/paging_windows.c")
        self.assertIn("APPLE_AGX_WDDM_READY_MEMORY_PAGING", paging)
        self.assertIn("NodeOrdinal != 0", callbacks)
        self.assertIn("DXGK_ENGINE_TYPE_3D", callbacks)
        self.assertIn("AdmissionReceiptNodeMetadata", callbacks)
        self.assertIn("return STATUS_SUCCESS", callbacks)
        self.assertIn("AdmissionReceiptNodeMetadata", header)

    def test_reserved_presentation_caps_remain_zero(self):
        lifecycle = self.read("src/lifecycle.c")

        self.assertNotIn("SupportSoftwareDeviceBitmaps", lifecycle)


if __name__ == "__main__":
    unittest.main()
