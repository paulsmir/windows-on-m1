"""Static gates for the stage-1 AppleAudio package (speakers muted by construction)."""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "drivers" / "audio" / "windows"
SOURCES = sorted((WIN / "src").glob("*.c"))


class AppleAudioWindowsPackageTests(unittest.TestCase):
    def test_inf_binds_only_the_audio_hid(self):
        inf = (WIN / "AppleAudio.inf").read_text()
        self.assertEqual(re.findall(r"ACPI\\APPL\d{4}", inf), ["ACPI\\APPL0006"])
        self.assertIn("Class=MEDIA", inf)
        self.assertIn("NTarm64", inf)
        body = "\n".join(l for l in inf.splitlines() if not l.lstrip().startswith(";"))
        self.assertNotRegex(body, r"(?i)speaker")

    def test_project_compiles_every_driver_source_and_no_speaker_module(self):
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        for src in SOURCES:
            self.assertIn(f"src\\{src.name}", proj)
        self.assertNotIn("speaker_protection", proj)
        self.assertNotIn("AA_DMA_BROKER_DEFINED", proj)
        self.assertNotIn("AA_JACK_DETECT_VERIFIED", proj)

    def test_driver_never_touches_speaker_hardware(self):
        forbidden = [
            r"TAS5770_", r"TAS2770_", r"SPEAKER_SDZ", r"AaGpio", r"\bbe_port\s*=",
            r"forbidden_port_mask\s*=", r"AaAmpOps", r"speakers\.", r"Sp[A-Z]\w*\(",
        ]
        for src in SOURCES + [WIN / "include" / "apple_audio_device.h"]:
            text = src.read_text()
            for pattern in forbidden:
                self.assertNotRegex(text, pattern, f"{src.name}: {pattern}")

    def test_driver_has_no_machine_or_soc_constants(self):
        # Portability rule: machine data only in config/*-audio.json and the
        # generated table; the driver selects it via ACPI AMID.
        files = SOURCES + list((WIN / "include").glob("*.h")) + [WIN / "AppleAudio.inf", WIN / "AppleAudio.vcxproj"]
        for f in files:
            text = f.read_text()
            self.assertNotRegex(text, r"(?i)\bj\d{3}\b|t8\d{3}|t60\d\d|J313_AUDIO_", f.name)
            self.assertNotRegex(text, r"0x2[0-9a-fA-F]{8}", f"{f.name}: physical address literal")
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("apple_audio_machines.generated.c", proj)
        self.assertIn("apple_audio_machine.c", proj)

    def test_acx_build_contract(self):
        # Checked against WDK 10.0.28000 ACX 1.1 headers; first builder build 2026-11-17.
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("ACX_VERSION_MAJOR=1;ACX_VERSION_MINOR=1", proj)
        self.assertIn("<KMDF_VERSION_MINOR>33</KMDF_VERSION_MINOR>", proj)
        self.assertIn("km\\acx\\km\\1.1", proj)
        self.assertIn("acxstub.lib", proj)
        self.assertIn("KmdfLibraryVersion=1.33", (WIN / "AppleAudio.inf").read_text())
        for src in SOURCES + list((WIN / "include").glob("*.h")):
            self.assertNotIn("VERIFY(acx)", src.read_text(), src.name)
        pkg = (WIN / "scripts" / "package-driver.ps1").read_text()
        self.assertIn("/os:10_NI_ARM64", pkg)
        self.assertIn("35F48BAE3E8BDCD1AC0BA7CFF66DDB6E063AF20B", pkg)

    def test_only_headphone_link_circuits_exist(self):
        # Exactly the headphone render circuit and the headset-mic capture circuit;
        # no speaker circuit can exist in this build.
        text = "\n".join(s.read_text() for s in SOURCES)
        self.assertEqual(len(re.findall(r"\bAcxCircuitCreate\s*\(", text)), 2)
        self.assertEqual(len(re.findall(r"\bAcxDeviceAddCircuit\s*\(", text)), 2)
        self.assertEqual(text.count("AcxCircuitSetCircuitType") + text.count("AcxCircuitInitSetCircuitType(init, AcxCircuitTypeRender)"), 1)
        self.assertEqual(text.count("AcxCircuitInitSetCircuitType(init, AcxCircuitTypeCapture)"), 1)
        self.assertNotRegex(text, r"(?i)speaker_link|AaSpeaker|L\"Speakers")

    def test_capture_fails_closed_and_shares_the_link(self):
        hp = (WIN / "src" / "headphone.c").read_text()
        # No headset microphone detected -> capture refused.
        self.assertIn("Dir == AA_RT_CAPTURE && !(Ctx->JackInserted && Ctx->HeadsetMic)", hp)
        self.assertIn("STATUS_DEVICE_NOT_CONNECTED", hp)
        # Link rate shared: a second user at another rate is refused.
        self.assertIn("Rate != Ctx->SampleRate", hp)
        # Capture alone never unmutes the headphone output.
        self.assertIn("Dir != AA_RT_RENDER)\n        status = RunBuilt(Ctx, c->plan_hp_mute(1, &plan), &plan);", hp)
        # Detection failure -> bias off, no mic.
        self.assertIn("c->plan_hs_bias_off(&plan)", hp)
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("*IsConnected = dev->JackInserted && dev->HeadsetMic;", circ)
        # Detection receipt read by AUDIO-M1 (H-J2a: timeout vs type).
        self.assertIn("HsReceipt(Ctx, status);", hp)
        for v in ("HsDetStatus", "HsDetResult", "HsMic"):
            self.assertIn(f'L"{v}"', hp)
        rec = (ROOT / "tools" / "audio" / "audio_record.ps1").read_text()
        for marker in ("AUDIO_M_FIRST_HALF", "AUDIO_M_SECOND_HALF", "AUDIO_M_DONE", "HsDetResult", "-PlayTone"):
            self.assertIn(marker.lstrip("-"), rec)

    def test_mixer_leaves_mute_only_by_ramp_in_render_run(self):
        # Regression: the mixer was pinned at mute (no ACX volume element cleared `Muted`),
        # so H2 would have been silent; and nothing ramped.  Rules now:
        hp = (WIN / "src" / "headphone.c").read_text()
        srcs = "\n".join(p.read_text() for p in SOURCES)
        self.assertNotIn("Muted", srcs)
        self.assertNotIn("mixer_reg(", srcs.replace("plan_mixer_ramp", ""))  # only the ramp plan writes the mixer
        self.assertEqual(hp.count("MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, HpTargetDb(Ctx)"), 1)
        start = hp[hp.index("static NTSTATUS HwStart"):hp.index("/* LinkLock held.  Executes")]
        self.assertLess(start.index("AaMcaPlanTxRun"), start.index("HpTargetDb(Ctx)"))  # after data flows
        self.assertIn("!rx", start[start.index("HpTargetDb") - 120:start.index("HpTargetDb")])
        stop = hp[hp.index("static VOID HwStop"):hp.index("static NTSTATUS HwStart")]
        self.assertLess(stop.index("AaHeadphoneMixerMute"), stop.index("AaMcaPlanTxStop"))  # mute first
        link = hp[hp.index("static NTSTATUS LinkAcquire"):hp.index("static VOID LinkRelease")]
        self.assertLess(link.index("AaHeadphoneMixerMute"), link.index("plan_unmute"))  # mute before HP power
        self.assertIn("hp_max_db", hp)
        probe = hp[hp.index("NTSTATUS AaHeadphoneProbe"):hp.index("/* ---------------------------------------------------------------- link")]
        self.assertLess(probe.index("plan_init"), probe.index("AaHeadphoneMixerMute(Ctx)"))
        # The only path to START is the FSM executor (which issues it only with the IRQ enabled).
        self.assertEqual(hp.count("HwStart(Ctx, Dir)"), 1)
        settle = hp[hp.index("static NTSTATUS Settle"):hp.index("/* LinkLock held: a channel error")]
        self.assertIn("case AA_ACT_START:", settle)

    def test_packet_sequence_and_dpc_race(self):
        hp = (WIN / "src" / "headphone.c").read_text()
        ad = (WIN / "src" / "admac.c").read_text()
        # Regression: Pause -> Run reset the ACX packet counter to 0.
        self.assertNotIn("CompletedPackets = 0", ad)
        self.assertEqual("\n".join(p.read_text() for p in SOURCES).count("CompletedPackets = 0"), 1)
        self.assertIn("Ev == AA_EV_PREPARE && Ctx->Fsm[Dir].acx == AA_ACX_STOP", hp)  # reset only Stop -> Pause
        self.assertIn("AdPushDescriptor(Ctx, S, AaRtPacketIndex(S->CompletedPackets))", ad)
        # Regression: Running was set before the descriptors were pushed, outside the lock.
        start = hp[hp.index("static NTSTATUS HwStart"):hp.index("/* LinkLock held.  Executes")]
        locked = start[start.index("WdfSpinLockAcquire"):start.index("WdfSpinLockRelease")]
        self.assertIn("AaAdmacStart(Ctx, s)", locked)
        self.assertIn("s->Running = NT_SUCCESS(status)", locked)
        stop = hp[hp.index("static VOID HwStop"):hp.index("static NTSTATUS HwStart")]
        self.assertLess(stop.index("s->Running = FALSE"), stop.index("AaAdmacStop"))

    def test_review_0160_dx_keeps_streams_and_mappings(self):
        # #1/#4 and re-review N1: D0Exit keeps tables and logical state; streams stop before
        # the interrupt goes and restart only after it is enabled again.
        dev = (WIN / "src" / "device.c").read_text()
        d0exit = dev[dev.index("NTSTATUS AaEvtD0Exit("):]
        self.assertIn("AaDartSuspend(ctx)", d0exit)
        self.assertNotIn("AaDartShutdown", d0exit)
        self.assertIn("AaStreamPowerEvent(ctx, AA_EV_D0_EXIT)", d0exit)
        self.assertIn("WdfWorkItemFlush(ctx->FaultWork)", d0exit)
        d0entry = dev[dev.index("NTSTATUS AaEvtD0Entry("):dev.index("NTSTATUS AaEvtD0EntryPostInterruptsEnabled")]
        self.assertLess(d0entry.index("AaHeadphoneProbe"), d0entry.index("AaDartResume"))
        self.assertLess(d0entry.index("AaDartResume"), d0entry.index("AaStreamPowerEvent(ctx, AA_EV_D0_ENTRY)"))
        self.assertNotIn("AA_EV_POST_IRQ_ENABLED", d0entry)
        post = dev[dev.index("NTSTATUS AaEvtD0EntryPostInterruptsEnabled"):dev.index("NTSTATUS AaEvtD0ExitPreInterruptsDisabled")]
        self.assertIn("AA_EV_POST_IRQ_ENABLED", post)
        pre = dev[dev.index("NTSTATUS AaEvtD0ExitPreInterruptsDisabled"):dev.index("NTSTATUS AaEvtD0Exit(")]
        self.assertIn("AA_EV_PRE_IRQ_DISABLE", pre)
        drv = (WIN / "src" / "driver.c").read_text()
        self.assertIn("pnp.EvtDeviceD0EntryPostInterruptsEnabled = AaEvtD0EntryPostInterruptsEnabled;", drv)
        self.assertIn("pnp.EvtDeviceD0ExitPreInterruptsDisabled = AaEvtD0ExitPreInterruptsDisabled;", drv)
        rel = dev[dev.index("NTSTATUS AaEvtReleaseHardware"):dev.index("NTSTATUS AaEvtD0Entry(")]
        self.assertIn("AaDartShutdown(ctx)", rel)  # tables freed only at ReleaseHardware
        dart = (WIN / "src" / "dart.c").read_text()
        susp = dart[dart.index("VOID AaDartSuspend"):dart.index("NTSTATUS AaDartResume")]
        self.assertNotIn("MmFreeContiguousMemory", susp)
        self.assertNotIn("RtlZeroMemory", susp)
        # No stream state outside the FSM.
        srcs = "\n".join(p.read_text() for p in SOURCES)
        for gone in ("ResumeRunning", "LinkSuspended", "->Prepared", ".Prepared"):
            self.assertNotIn(gone, srcs)

    def test_review_0160_jack_timer_cannot_rearm_after_stop(self):
        hp = (WIN / "src" / "headphone.c").read_text()
        cb = hp[hp.index("VOID AaJackPollTimer"):hp.index("VOID AaJackPollStart")]
        locked = cb[cb.index("WdfWaitLockAcquire(ctx->JackLock"):cb.index("WdfWaitLockRelease(ctx->JackLock")]
        self.assertIn("if (ctx->JackPollEnabled)", locked)
        self.assertIn("WdfTimerStart", locked)
        stop = hp[hp.index("VOID AaJackPollStop"):]
        self.assertLess(stop.index("JackPollEnabled = FALSE"), stop.index("WdfTimerStop(Ctx->JackTimer, TRUE)"))
        dev = (WIN / "src" / "device.c").read_text()
        self.assertNotIn("WdfTimerStart", dev)
        self.assertEqual(dev.count("AaJackPollStop(ctx)"), 2)  # D0Exit and ReleaseHardware
        i2c = (WIN / "src" / "i2c.c").read_text()
        self.assertEqual(i2c.count("!Ctx->Mem[AA_MMIO_CODEC_I2C].Virtual)\n        return STATUS_DEVICE_NOT_READY"), 2)

    def test_review_0160_stream_slot_owned_until_cleanup(self):
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("attr.EvtCleanupCallback = AaEvtStreamCleanup;", circ)
        rel = circ[circ.index("static NTSTATUS AaEvtStreamReleaseHardware"):circ.index("static NTSTATUS AaEvtStreamRun")]
        self.assertNotIn("Stream = NULL", rel)
        self.assertIn("status = AaStreamEvent(dev, dir, AA_EV_CREATE);", circ)
        # Re-review N3: owner tokens in the stream context; whichever of FreeRtPackets/cleanup
        # runs first frees, the other finds the token clear; cleanup above PASSIVE is deferred.
        free = circ[circ.index("static VOID AaEvtFreeRtPackets"):circ.index("static VOID SlotTeardown")]
        self.assertLess(free.index("if (!sc->OwnsPackets)\n        return;"), free.index("FreeSlotPackets"))
        self.assertLess(free.index("sc->OwnsPackets = FALSE;"), free.index("FreeSlotPackets"))
        clean = circ[circ.index("static VOID AaEvtStreamCleanup"):circ.index("VOID AaCleanupWork")]
        self.assertLess(clean.index("sc->OwnsPackets = FALSE;"), clean.index("SlotTeardown(dev, sc->Dir, packets)"))
        self.assertIn("WdfWorkItemEnqueue(dev->CleanupWork)", clean)
        tear = circ[circ.index("static VOID SlotTeardown"):circ.index("static VOID AaEvtStreamCleanup")]
        self.assertLess(tear.index("AA_EV_RELEASE"), tear.index("FreeSlotPackets"))
        self.assertLess(tear.index("FreeSlotPackets"), tear.index("AA_EV_CLEANUP"))
        dart = (WIN / "src" / "dart.c").read_text()
        resume = dart[dart.index("NTSTATUS AaDartResume"):dart.index("/* ReleaseHardware only")]
        self.assertIn("if (b->Va && !b->Mapped)", resume)  # rebalance with an open stream: remap

    def test_review_0160_admac_error_stops_muted_and_counts(self):
        ad = (WIN / "src" / "admac.c").read_text()
        self.assertIn("InterlockedOr(&S->ErrPending", ad)
        fault = ad[ad.index("static BOOLEAN AdFault"):ad.index("/* Drain one report")]
        for needle in ("S->Running = FALSE", "S->Faulted = TRUE", "S->AdmacErrors++", "AaAdmacStop(Ctx, S)"):
            self.assertIn(needle, fault)
        self.assertIn("WdfWorkItemEnqueue(ctx->FaultWork)", ad)
        hp = (WIN / "src" / "headphone.c").read_text()
        work = hp[hp.index("VOID AaFaultWork"):]
        # Re-review N4: the fault becomes an FSM event under LinkLock (mute via the STOP action).
        self.assertIn("WdfWaitLockAcquire(ctx->LinkLock", work)
        self.assertIn("TakeFault(ctx,", work)
        self.assertIn('L"AdmacErrTx"', work)
        take = hp[hp.index("static VOID TakeFault"):hp.index("/* One event for one direction")]
        self.assertIn("AA_EV_ADMAC_ERROR", take)
        ev = hp[hp.index("NTSTATUS AaStreamEvent"):hp.index("/* One device power event")]
        self.assertLess(ev.index("TakeFault(Ctx, Dir)"), ev.index("AaFsmEvent(&Ctx->Fsm[Dir], Ev)"))

    def test_review_0170_hsdetect_only_without_prepared_capture(self):
        hp = (WIN / "src" / "headphone.c").read_text()
        self.assertIn("Ctx->JackInserted && AaFsmHsDetectAllowed(&Ctx->Fsm[AA_RT_CAPTURE])", hp)
        self.assertEqual(hp.count("HsDetect(Ctx);"), 1)

    def test_format_constants_have_one_source(self):
        srcs = "\n".join(p.read_text() for p in SOURCES)
        self.assertIn("AaAdmacFifoBytes(AA_HP_CONTAINER_BYTES)", srcs)
        self.assertIn("AaAdmacPlanChannelSetup(ch, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS", srcs)
        self.assertNotRegex(srcs, r"0x30u \* 4u|nChannels = 2;|wBitsPerSample = 32;|plan_configure\(sclk, Rate, 2, 4")

    def test_dma_length_is_the_acx_packet_size(self):
        # Regression: descriptors and positions used the 16 KiB-rounded allocation.
        ad = (WIN / "src" / "admac.c").read_text()
        self.assertIn("AaAdmacDescriptor(S->Packets[Packet].Iova, S->PacketBytes, words)", ad)
        self.assertNotIn(".Bytes, words)", ad)
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("AaRtPacketValid(PacketSize, AA_FRAME_BYTES", circ)
        self.assertIn("AaRtPositionFrames(done, StrmOf(Stream)->PacketBytes, AA_FRAME_BYTES)", circ)
        self.assertNotIn("Packets[0].Bytes / AA_FRAME_BYTES", circ)
        dart = (WIN / "src" / "dart.c").read_text()
        self.assertIn("AaRtIovaOffset(Dir, Index,", dart)

    def test_dart_ownership_fails_closed(self):
        dart = (WIN / "src" / "dart.c").read_text()
        self.assertIn("AaDartLocked(READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_CONFIG)))", dart)
        self.assertIn("AaDmaRangeAllowed(", dart)
        self.assertIn("ram_identity_base", dart)
        self.assertNotIn("BYPASS", dart.replace("never set to bypass", ""))
        self.assertIn("AaDartShutdown(ctx)", (WIN / "src" / "device.c").read_text())
        # only the plan builders write DART registers (offsets checked in the C tests)
        self.assertEqual(dart.count("WRITE_REGISTER_ULONG"), 0)

    def test_resources_are_validated_against_the_generated_contract(self):
        device = (WIN / "src" / "device.c").read_text()
        self.assertIn("ctx->Machine->mmio[mem].base", device)
        self.assertIn("AaMachineFind(", device)
        self.assertIn("STATUS_DEVICE_CONFIGURATION_ERROR", device)
        hw = (WIN / "src" / "hw_exec.c").read_text()
        self.assertIn("offset + 4 > Ctx->Mem[mem].Length", hw)

    def test_power_down_paths_quiesce(self):
        device = (WIN / "src" / "device.c").read_text()
        d0exit = device.split("NTSTATUS AaEvtD0Exit(", 1)[1]
        # Hardware is always quiesced at D0Exit (mute, DMA, clocks); logical state is kept (review 0160).
        self.assertIn("AaStreamPowerEvent(ctx, AA_EV_D0_EXIT)", d0exit)
        rel = device[device.index("NTSTATUS AaEvtReleaseHardware"):device.index("NTSTATUS AaEvtD0Entry(")]
        self.assertIn("AaStreamPowerEvent(ctx, AA_EV_D0_EXIT)", rel)


if __name__ == "__main__":
    unittest.main()
