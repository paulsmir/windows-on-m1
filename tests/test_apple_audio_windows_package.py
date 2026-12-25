"""Static gates for the AppleAudio package.

Speakers: stage 3 code exists but is unreachable by default (SPEAKER_STAGE3.md): it compiles
only with the build flag AaSpeakerProtection (default false), and even then only the INF switch
SpeakerProtection (written 0 at every install) can enable the speaker model.  Outside
src/speaker.c, speaker code exists only inside #ifdef AA_SPEAKER_PROTECTION blocks.
"""
from pathlib import Path
import json
import math
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
WIN = ROOT / "drivers" / "audio" / "windows"
SOURCES = sorted((WIN / "src").glob("*.c"))
SPEAKER_GLUE = WIN / "src" / "speaker.c"
FLAG_BLOCK = re.compile(r"#ifdef AA_SPEAKER_PROTECTION\n.*?#endif[^\n]*\n", re.S)


def _src(name):
    return (WIN / "src" / name).read_text()


def without_speaker_blocks(text):
    """Default-build view of a source: the flag-guarded blocks removed (nested #if blocks inside
    a flag block belong to it)."""
    out, depth = [], 0
    for line in text.splitlines(keepends=True):
        word = line.strip()
        if depth == 0:
            if word == "#ifdef AA_SPEAKER_PROTECTION":
                depth = 1
                continue
            out.append(line)
            continue
        if re.match(r"#\s*if", word):
            depth += 1
        elif re.match(r"#\s*endif", word):
            depth -= 1
    return "".join(out)


class AppleAudioKernelHeaderTests(unittest.TestCase):
    def test_common_headers_take_integer_types_from_apple_audio_hw(self):
        # A common header that includes <stdint.h> breaks the kernel build (MSVC C4005/C4142 under /WX): the
        # kernel types come from apple_audio_hw.h's AA_KERNEL_MODE block (apple_audio_i2c.h 2026-11-17,
        # speaker_sdz_page.h 2026-11-19 in the AA_SPEAKER_PROTECTION build).
        inc = ROOT / "drivers" / "audio" / "common" / "include"
        for h in sorted(inc.glob("*.h")):
            if h.name == "apple_audio_hw.h":
                continue
            self.assertNotRegex(h.read_text(), r"(?m)^\s*#\s*include\s*<std(int|def|bool)\.h>", h.name)


class AppleAudioWindowsPackageTests(unittest.TestCase):
    def test_inf_binds_only_the_audio_hid(self):
        inf = (WIN / "AppleAudio.inf").read_text()
        self.assertEqual(re.findall(r"ACPI\\APPL\d{4}", inf), ["ACPI\\APPL0006"])
        self.assertIn("Class=MEDIA", inf)
        self.assertIn("NTarm64", inf)
        body = "\n".join(l for l in inf.splitlines() if not l.lstrip().startswith(";"))
        # Speaker tokens: the stage 3 switch, written 0 (no NOCLOBBER: a reinstall resets it), and the speaker
        # circuit's interface (track B; named review item "speaker endpoint": the interface is enabled only when
        # the AaSpeakerProtection build adds the "Speakers" circuit, which needs the switch at 1).
        speaker_lines = re.findall(r"(?im)^.*speaker.*$", body)
        self.assertEqual(speaker_lines[0], "HKR,,SpeakerProtection,0x00010001,0")
        self.assertEqual(sorted(speaker_lines[1:]), sorted([
            "AddInterface=%KSCATEGORY_AUDIO%,%KSNAME_Speakers%,AppleAudio.I.Speakers",
            "AddInterface=%KSCATEGORY_RENDER%,%KSNAME_Speakers%,AppleAudio.I.Speakers",
            "AddInterface=%KSCATEGORY_REALTIME%,%KSNAME_Speakers%,AppleAudio.I.Speakers",
            "[AppleAudio.I.Speakers]", "AddReg=AppleAudio.I.Speakers.AddReg", "[AppleAudio.I.Speakers.AddReg]",
            "HKR,,FriendlyName,,%AppleAudio.Speakers.szPname%",
            'AppleAudio.Speakers.szPname="Speakers"', 'KSNAME_Speakers="Speakers"']))

    def test_project_compiles_every_driver_source_and_no_speaker_module(self):
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        for src in SOURCES:
            self.assertIn(f"src\\{src.name}", proj)
        # Speaker modules only in the flag's ItemGroup; the flag defaults to false.
        self.assertIn("<AaSpeakerProtection Condition=\"'$(AaSpeakerProtection)' == ''\">false</AaSpeakerProtection>", proj)
        self.assertIn("<AaSpeakerDefines Condition=\"'$(AaSpeakerProtection)' == 'true'\">AA_SPEAKER_PROTECTION=1;</AaSpeakerDefines>", proj)
        gated = re.search(r"<ItemGroup Condition=\"'\$\(AaSpeakerProtection\)' == 'true'\">(.*?)</ItemGroup>", proj, re.S)
        self.assertTrue(gated)
        default_proj = proj.replace(gated.group(0), "")
        for mod in ("speaker", "spk_model", "AA_SPEAKER_PROTECTION=1"):
            self.assertNotIn(mod, default_proj.replace("AaSpeakerProtection", "").replace("AaSpeakerDefines", "")
                             .split("<ItemDefinitionGroup>")[1], mod)
        for mod in ("src\\speaker.c", "speaker_protection.c", "speaker_supervisor.c", "apple_audio_spk_model.c"):
            self.assertIn(mod, gated.group(1))
        self.assertNotIn("AA_DMA_BROKER_DEFINED", proj)
        self.assertNotIn("AA_JACK_DETECT_VERIFIED", proj)

    def test_driver_never_touches_speaker_hardware(self):
        forbidden = [
            r"TAS5770_", r"TAS2770_", r"SPEAKER_SDZ", r"AaGpio", r"\bbe_port\s*=",
            r"forbidden_port_mask\s*=", r"AaAmpOps", r"speakers\.", r"Sp[A-Z]\w*\(",
        ]
        for src in [s for s in SOURCES if s != SPEAKER_GLUE] + [WIN / "include" / "apple_audio_device.h"]:
            text = without_speaker_blocks(src.read_text())
            for pattern in forbidden:
                self.assertNotRegex(text, pattern, f"{src.name}: {pattern}")

    def test_speaker_stage3_present_but_unreachable(self):
        glue = SPEAKER_GLUE.read_text()
        # The whole glue file is the flag's.
        code = re.sub(r"/\*.*?\*/", "", glue, flags=re.S).strip()
        self.assertTrue(code.startswith('#include "apple_audio_device.h"\n\n#ifdef AA_SPEAKER_PROTECTION'))
        self.assertTrue(code.endswith("#endif"))
        # The switch: device hardware key, default 0, enabled only on exactly 1.
        prep = glue[glue.index("VOID AaSpeakerPrepare"):glue.index("/* Protection timer")]
        self.assertIn('L"SpeakerProtection"', prep)
        self.assertIn("ULONG on = 0;", prep)
        self.assertIn("on = 0;", prep.split("WdfRegistryQueryULong")[1])
        self.assertIn("SsPrepare(&Ctx->Spk, Ctx->Machine, on == 1u, 0, Now100ns())", prep)
        self.assertEqual(glue.count("SsPrepare("), 1)
        # Every hook outside the glue is flag-guarded and only submits model events.
        for f in SOURCES + [WIN / "include" / "apple_audio_device.h"]:
            if f == SPEAKER_GLUE:
                continue
            text = f.read_text()
            self.assertNotRegex(without_speaker_blocks(text), r"AaSpeaker|SpkTimer|ss_ctx|AA_SE_|AaSpk", f.name)
        dev = (WIN / "src" / "device.c").read_text()
        for ev in ("AA_SE_D0_ENTRY", "AA_SE_POST_IRQ", "AA_SE_PRE_IRQ", "AA_SE_D0_EXIT", "AA_SE_RELEASE_HW"):
            self.assertIn(f"AaSpeakerEvent(", dev[dev.index(ev) - 80:dev.index(ev)], ev)
        # Speaker teardown precedes the headphone model's; RELEASE_HW ends the timer's re-arm
        # (res_wanted) before WdfTimerStop cancels a queued tick and waits for a running one.
        rel = dev[dev.index("NTSTATUS AaEvtReleaseHardware"):dev.index("NTSTATUS AaEvtD0Entry(")]
        self.assertLess(rel.index("AA_SE_RELEASE_HW"), rel.index("WdfTimerStop(ctx->SpkTimer, TRUE)"))
        self.assertLess(rel.index("AA_SE_RELEASE_HW"), rel.index("AA_ME_RELEASE_HW"))
        pre = dev[dev.index("NTSTATUS AaEvtD0ExitPreInterruptsDisabled"):dev.index("NTSTATUS AaEvtD0Exit(")]
        self.assertLess(pre.index("AA_SE_PRE_IRQ"), pre.index("AA_ME_PRE_IRQ"))
        # The glue never writes amp registers except through supervisor plans, and the only
        # digital-volume source is SsAmpPlan (SpAmpDvcReg).
        self.assertNotRegex(glue, r"TAS2770_REG|Tas2770Plan|PLAY_CFG2|dvc_lock_floor")
        self.assertIn("SsAmpPlan(&Ctx->Spk, A, &plan)", glue)
        # P1 (track A): AmpRun runs the gated executor through the amp I2C adapter (test_amp_i2c_adapter).
        # P2: SDZ requests go to the guard page through the protocol only.  P3 TX (track B): LinkAction hands
        # the model's link actions to speaker_stream.c (AppleAudioSpeakerStreamTests).
        sdz = glue[glue.index("static NTSTATUS SdzRequest"):]
        sdz = sdz[:sdz.index("\n}\n")]
        self.assertIn("SsSdzRequest(&Ctx->Spk, Ctrl, LeaseEnd)", sdz)
        self.assertNotRegex(sdz, r"REGISTER|Mem\[")
        # A failed SDZ bring-up drops SDZ before reporting.
        rel_exec = glue[glue.index("case AA_SA_SDZ_RELEASE:"):glue.index("case AA_SA_SDZ_RENEW:")]
        self.assertIn("(VOID)SdzRequest(Ctx, AA_SDZ_CTRL_DROP, 0u);", rel_exec)
        # re-review N1: RENEW is its own opcode (never a re-grant), RELEASE only from SDZ_RELEASE.
        renew = glue[glue.index("case AA_SA_SDZ_RENEW:"):glue.index("case AA_SA_SDZ_LOW:")]
        self.assertIn("SdzRequest(Ctx, AA_SDZ_CTRL_RENEW,", renew)
        self.assertEqual(glue.count("SdzRequest(Ctx, AA_SDZ_CTRL_RELEASE,"), 1)
        # Cross-review 2026-11-17:
        code = re.sub(r"/\*.*?\*/", "", glue, flags=re.S)
        # finding 3: the speaker model's own lock - no headphone lock anywhere in the glue's code;
        self.assertNotIn("LinkLock", code)
        self.assertGreaterEqual(code.count("WdfWaitLockAcquire(Ctx->SpkLock") + code.count("WdfWaitLockAcquire(ctx->SpkLock"), 3)
        # finding 4: a failed SDZ drop is reported as failed (no unconditional success);
        low = code[code.index("case AA_SA_SDZ_LOW:"):code.index("case AA_SA_AMP_DVC:")]
        self.assertIn("status = SdzRequest(Ctx, AA_SDZ_CTRL_DROP, 0u);", low)
        self.assertNotIn("return TRUE", low)
        # finding 8: one-shot passive timer re-armed in its callback (the jack timer's pattern);
        self.assertNotIn("WDF_TIMER_CONFIG_INIT_PERIODIC", code)
        timer = code[code.index("VOID AaSpeakerTimer"):code.index("NTSTATUS AaSpeakerCreate")]
        self.assertIn("WdfTimerStart(Timer, WDF_REL_TIMEOUT_IN_MS(SS_TICK_MS))", timer)
        # time before every event, limit moves after it; renewals and leases from the supervisor.
        sub = code[code.index("static VOID SubmitLocked"):code.index("VOID AaSpeakerEvent")]
        self.assertLess(sub.index("SsElapse("), sub.index("AaSpkEvent("))
        self.assertIn("SsLimitEvent(&Ctx->Spk)", sub)
        # F-B1: the model's end goes to the page layer, which computes the milliseconds at the write
        self.assertEqual(code.count("SsLeaseEnd(&Ctx->Spk, A)"), 2)
        self.assertNotIn("SsLeaseMs(", code)

    def test_sdz_guard_page_glue(self):
        # P2 guest side (SPEAKER_STAGE3 4.7b): the guard page is touched only by speaker.c's two
        # accessors, aligned 32-bit, inside the page and the mapped length, all ones when unmapped
        # (= page lost: fail closed); the protocol (speaker_sdz_page.c) is the only caller.
        glue = SPEAKER_GLUE.read_text()
        code = re.sub(r"/\*.*?\*/", "", glue, flags=re.S)
        # two accessors, plus the attach that checks the mapping exists
        self.assertEqual(code.count("Mem[AA_MMIO_SDZ_GUARD]"), 3)
        self.assertEqual(code.count("Mem[AA_MMIO_SDZ_GUARD].Virtual ?"), 1)
        self.assertNotRegex(code, r"REGISTER_U(LONG64|SHORT|CHAR)|REGISTER_BUFFER|RtlCopyMemory|memcpy")
        rd = code[code.index("static uint32_t PageRead"):]
        rd = rd[:rd.index("\n}\n")]
        self.assertIn("READ_REGISTER_ULONG((volatile ULONG *)(m->Virtual + Offset))", rd)
        self.assertIn("return SDZP_DROPPED;", rd)
        wr = code[code.index("static void PageWrite"):]
        wr = wr[:wr.index("\n}\n")]
        self.assertIn("WRITE_REGISTER_ULONG((volatile ULONG *)(m->Virtual + Offset), Value)", wr)
        for body in (rd, wr):
            self.assertIn("!m->Virtual || (Offset & 3u) || Offset >= SDZP_PAGE_BYTES || (SIZE_T)Offset + 4u > m->Length", body)
        self.assertEqual(code.count("READ_REGISTER_ULONG(") + code.count("WRITE_REGISTER_ULONG("), 2)
        # Attach right after SsPrepare (no page range = no page: every RELEASE refused, receipt says so);
        # detach with the resources.
        prep = code[code.index("VOID AaSpeakerPrepare"):code.index("VOID AaSpeakerTimer")]
        self.assertLess(prep.index("SsPrepare("), prep.index("SdzpAttach(&Ctx->Spk.page"))
        self.assertIn("Ctx->Mem[AA_MMIO_SDZ_GUARD].Virtual ? &Ctx->SpkPageIo : NULL", prep)
        ev = code[code.index("VOID AaSpeakerEvent"):code.index("VOID AaSpeakerPrepare")]
        self.assertLess(ev.index("SubmitLocked(Ctx, ev);"), ev.index("SdzpDetach(&Ctx->Spk.page)"))
        self.assertIn("Kind == AA_SE_RELEASE_HW", ev)
        # L7 minimal mode: ask only while the speaker model is off (no amp access exists then);
        # the receipt at PrepareHardware and at every live publication of the jack poll.
        self.assertIn("SdzpProbe(&Ctx->Spk.page, on != 1u, &Ctx->SpkProbe)", prep)
        self.assertIn("AaSpeakerGuardReceipt(Ctx);", prep)
        # Architect 2026-11-19: the L7 probe never asks RELEASE on a RELEASE-level image.  Until the
        # v4 facts register it is compiled only with the explicit /p:AaSdzL7Probe=true (GUARD-level
        # L7 package); the default flag build has no probe.
        probe_block = re.compile(r"#ifdef AA_SDZ_L7_PROBE\n.*?#endif[^\n]*\n", re.S)
        self.assertEqual(len(probe_block.findall(glue)), 1)
        self.assertIn("SdzpProbe(", probe_block.search(glue).group(0))
        self.assertNotIn("SdzpProbe(", probe_block.sub("", glue))
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("<AaSdzL7Probe Condition=\"'$(AaSdzL7Probe)' == ''\">false</AaSdzL7Probe>", proj)
        self.assertIn("<AaSdzL7Defines Condition=\"'$(AaSpeakerProtection)' == 'true' And '$(AaSdzL7Probe)' == 'true'\">"
                      "AA_SDZ_L7_PROBE=1;</AaSdzL7Defines>", proj)
        self.assertEqual(proj.count("AA_SDZ_L7_PROBE=1"), 1)
        self.assertIn("$(AaSpeakerDefines)$(AaSdzL7Defines)", proj)
        for f in SOURCES + list((WIN / "include").glob("*.h")) + [WIN / "AppleAudio.inf"]:
            if f != SPEAKER_GLUE:
                self.assertNotIn("AA_SDZ_L7_PROBE", f.read_text(), f.name)
        # Clock ratio (architect 2026-11-19): two samples >= 100 ms apart at PrepareHardware of the
        # interrupt time and the generic timer's virtual count (CNTVCT, the counter m1n1 measures with)
        # plus CNTFRQ, count only, into the receipt.
        self.assertIn("_ReadStatusReg(ARM64_CNTVCT)", code)
        self.assertIn("_ReadStatusReg(AA_ARM64_CNTFRQ)", code)
        clk = code[code.index("static VOID ClockSample"):]
        clk = clk[:clk.index("\n}\n")]
        self.assertEqual(clk.count("KeQueryInterruptTime()"), 2)
        self.assertEqual(clk.count("_ReadStatusReg(ARM64_CNTVCT)"), 2)
        self.assertIn("due.QuadPart = -10ll * 1000ll * AA_CLOCK_SAMPLE_MS;", clk)
        self.assertIn("#define AA_CLOCK_SAMPLE_MS 100", code)
        self.assertLess(prep.index("ClockSample(Ctx)"), prep.index("AaSpeakerGuardReceipt(Ctx);"))
        rcpt_fn = code[code.index("VOID AaSpeakerGuardReceipt"):]
        self.assertIn("SsReceipt(&Ctx->Spk, &Ctx->SpkProbe, &Ctx->SpkClock, r);", rcpt_fn[:rcpt_fn.index("\n}\n")])
        rcpt = code[code.index("VOID AaSpeakerGuardReceipt"):]
        rcpt = rcpt[:rcpt.index("\n}\n")]
        self.assertIn('L"SdzGuardRcpt"', rcpt)
        self.assertIn("KeGetCurrentIrql() != PASSIVE_LEVEL", rcpt)
        self.assertLess(rcpt.index("WdfWaitLockAcquire(Ctx->SpkLock"), rcpt.index("SsReceipt("))
        self.assertLess(rcpt.index("SsReceipt("), rcpt.index("WdfWaitLockRelease(Ctx->SpkLock"))
        hp = (WIN / "src" / "headphone.c").read_text()
        live = hp[hp.index("if (++ctx->LiveTick % 2u == 0) {"):hp.index("WdfWaitLockAcquire(ctx->JackLock")]
        self.assertIn("#ifdef AA_SPEAKER_PROTECTION\n        AaSpeakerGuardReceipt(ctx);\n#endif", live)
        # retries come from the protection timer, after the protection tick mirror, before TICK
        timer = code[code.index("VOID AaSpeakerTimer"):code.index("NTSTATUS AaSpeakerCreate")]
        self.assertLess(timer.index("SsTick("), timer.index("SsSdzRetryEvent(&ctx->Spk)"))
        self.assertLess(timer.index("SsSdzRetryEvent(&ctx->Spk)"), timer.index("SubmitLocked(ctx, tick)"))
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        for field in ("struct sdzp_io SpkPageIo;", "struct sdzp_probe SpkProbe;", "ULONG SpkRcptPublishes;",
                      "VOID AaSpeakerGuardReceipt(_In_ PAA_DEVICE_CONTEXT Ctx);"):
            self.assertIn(field, hdr)
            self.assertNotIn(field, without_speaker_blocks(hdr))

    def test_sdz_guard_receipt_decoder_matches_struct(self):
        # d0-receipt-decode.ps1 prints SdzGuardRcpt field by field in struct sdzp_rcpt order.
        hdr = (ROOT / "drivers" / "audio" / "common" / "include" / "speaker_sdz_page.h").read_text()
        body = hdr[hdr.index("struct sdzp_rcpt {") + len("struct sdzp_rcpt {"):]
        body = re.sub(r"/\*.*?\*/", "", body[:body.index("};")], flags=re.S)
        fields = []
        for decl in re.findall(r"uint32_t ([^;]+);", body):
            for name in decl.split(","):
                fields.append(name.strip())
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        listed = re.search(r"\$SdzFields = @\(([^)]*)\)", ps, re.S).group(1)
        self.assertEqual(re.findall(r"'([^']+)'", listed), fields)
        sizes = dict(re.findall(r"(SDZP_\w+) = (\d+)", re.search(r"\$SdzSizes = @\{([^}]*)\}", ps).group(1)))
        used = set(re.findall(r"\[(SDZP_\w+)\]", body))
        defines = {k: v for k, v in re.findall(r"#define (SDZP_\w+) (\d+)u", hdr) if k in used}
        defines["SDZP_R_SLOTS"] = re.search(r"SDZP_R_SLOTS = (\d+)", hdr).group(1)
        self.assertEqual(set(defines), used)
        self.assertEqual(sizes, defines)
        self.assertIn("$p.SdzGuardRcpt", ps)
        self.assertIn("#define SDZP_RCPT_VERSION 7u", hdr)  # v6: guard round 5 (reason 14, REENTRY_LOWS, BAD_OPCODE drops)
        self.assertIn("'STAGE2'", ps)
        for word in ("reentryLows", "dropsBadOpcode"):
            self.assertIn(word, ps)
        # layout 4 (protocol v4): RESULT, FACTS, DENIALS / DENY, the long-gap ring, the since-clear
        # and covered poll gaps, the foreign-writer count, the probe's FACTS
        for word in ("RESULT", "FACTS", "DENY", "long gaps", "since clear", "covered", "foreign",
                     "not asked: RELEASE level"):
            self.assertIn(word, ps)
        # the decoder reads any key (synthetic receipts on the builder), the service key by default
        self.assertRegex(ps, r"(?s)^(#[^\n]*\n)*param\(\[string\]\$Key = 'HKLM:\\SYSTEM\\CurrentControlSet\\Services\\AppleAudio\\Parameters'\)")
        self.assertIn("$p = Get-ItemProperty $Key", ps)
        for word in ("gate refused", "clock ratio"):
            self.assertIn(word, ps)

    def test_amp_writes_only_through_the_gate(self):
        # SPEAKER_STAGE3 4.8 condition 1 (named review item): every TAS2770 register write of the
        # driver passes the one gate, SsAmpGate (speaker_amp_gate.c's write list and clamps).
        common = ROOT / "drivers" / "audio" / "common"
        csrc = {f.name: re.sub(r"/\*.*?\*/", "", f.read_text(), flags=re.S) for f in (common / "src").glob("*.c")}
        # amp ops are built only by the TAS2770 plans (AmpPush in apple_audio_codecs.c) ...
        for name, text in csrc.items():
            if name not in ("apple_audio_codecs.c", "speaker_amp_gate.c"):
                self.assertNotIn("AA_BLOCK_AMP", text, name)
            if name != "apple_audio_codecs.c":
                self.assertNotIn("AmpPush(", text, name)
        codecs = csrc["apple_audio_codecs.c"]
        for fn in re.findall(r"\n(?:static )?\w[\w ]*\b(\w+)\([^;{]*\)\n\{", codecs):
            body = codecs[codecs.index(fn + "("):]
            body = body[:body.index("\n}\n")]
            if "AmpPush(" in body:
                self.assertTrue(fn.startswith("Tas2770Plan") or fn == "AmpPush", fn)
        # ... and only the supervisor builds them
        for name, text in csrc.items():
            if name != "apple_audio_codecs.c":
                calls = set(re.findall(r"\b(Tas2770Plan\w+)\(", text))
                self.assertTrue(not calls or name == "speaker_supervisor.c", (name, calls))
        # The driver: no amp op, no TAS2770 plan, no amp address outside the gated executor; the
        # generic plan executor has no amp block; every I2C write goes to the codec address.
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        for src in SOURCES:
            text = re.sub(r"/\*.*?\*/", "", src.read_text(), flags=re.S)
            self.assertNotIn("AA_BLOCK_AMP", text, src.name)
            self.assertNotRegex(text, r"Tas2770Plan|AgPlan\(|AgOp\(", src.name)
            for call in re.findall(r"AaI2cWrite\(([^;]*)\);", text):
                if not call.startswith("_In_"):
                    self.assertIn("Ctx->Machine->hp_codec.i2c_addr", call, src.name)
        run = glue[glue.index("static NTSTATUS AmpRun"):]
        run = run[:run.index("\n}\n")]
        # the one executor: gate, then the transfers; "volume written" only on completed transfers
        self.assertIn("SsAmpExecute(&Ctx->Spk, AmpBus(Ctx), Plan)", run)  # NULL until both controllers are up
        self.assertIn("if (r == SS_AMP_REFUSED)\n        return STATUS_ACCESS_DENIED;", run)
        self.assertEqual(glue.count("SsAmpExecute("), 1)
        self.assertNotIn("SsAmpGate(", glue)
        sup = csrc["speaker_supervisor.c"]
        exe = sup[sup.index("int SsAmpExecute("):]
        exe = exe[:exe.index("\n}\n")]
        self.assertIn("SsAmpGate(ss, plan, &gated)", exe)
        self.assertLess(exe.index("SsAmpGate("), exe.index("bus->write("))
        self.assertNotRegex(exe[exe.index("SsAmpGate("):], r"plan->ops")  # only the gated copy is written
        self.assertIn("AgDone(&ss->gate,", exe)
        for name, text in csrc.items():
            calls = len(re.findall(r"\bSsAmpGate\(", text))
            if name == "speaker_supervisor.c":
                self.assertEqual(calls, 2, name)  # definition + the call in SsAmpExecute
            else:
                self.assertEqual(calls, 0, name)
        # every amp plan the glue builds is handed to AmpRun
        for m in re.finditer(r"(SsAmpInitPlan|SsAmpPlan)\(&Ctx->Spk, \w+, &plan\)", glue):
            line = glue[m.start():glue.index("\n", m.start())]
            self.assertIn("AmpRun(Ctx, &plan)", line)
        self.assertEqual(glue.count("AmpRun(Ctx, &plan)"), 2)
        self.assertIn("..\\common\\src\\speaker_amp_gate.c", (WIN / "AppleAudio.vcxproj").read_text())

    def test_amp_i2c_adapter(self):
        # F3 (B3 precondition): the amp I2C adapter behind the gate.  Each amp's controller and 7-bit address come
        # only from the machine table; I2C1 is brought up with the same common sequence as I2C3; every amp
        # transfer holds the codec's I2cLock (I2C3 is shared with the codec and headset detection); writes are
        # exactly 2 bytes [reg, value]; reads are 1 byte, and any failure (timeout, NAK, arbitration, jam, RX
        # empty) is a failed transfer; the adapter is reachable only as the ss_amp_bus of the gated executor.
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        i2c = re.sub(r"/\*.*?\*/", "", (WIN / "src" / "i2c.c").read_text(), flags=re.S)

        def body(text, sig):
            b = text[text.index(sig):]
            return b[:b.index("\n}\n")]

        wr = body(glue, "static int AmpBusWrite(")
        rd = body(glue, "static int AmpBusRead(")
        for b in (wr, rd):
            self.assertIn("l = &Ctx->Machine->amps.link[Amp];", b)
            self.assertIn("if (!AmpRoleOk(Ctx, l->i2c_role))", b)
            self.assertLess(b.index("WdfWaitLockAcquire(Ctx->I2cLock, NULL);"), b.index("AaI2c"))
            self.assertLess(b.index("AaI2c"), b.index("WdfWaitLockRelease(Ctx->I2cLock);"))
            self.assertIn("NT_SUCCESS(status) ? 0 : -1", b)
        self.assertIn("UCHAR buf[2];", wr)
        self.assertIn("status = AaI2cWriteOn(Ctx, l->i2c_role, l->i2c_addr, buf, 2);", wr)
        self.assertIn("status = AaI2cReadRegOn(Ctx, l->i2c_role, l->i2c_addr, (UCHAR)Reg, &v, 1);", rd)
        ok = body(glue, "static BOOLEAN AmpRoleOk(")
        self.assertIn("Role == AA_MMIO_CODEC_I2C", ok)
        self.assertIn("Role == AA_MMIO_AMP_I2C", ok)
        # the only callers of the role-generic transfers: the codec wrappers in i2c.c and the adapter
        for src in SOURCES:
            text = re.sub(r"/\*.*?\*/", "", src.read_text(), flags=re.S)
            n = len(re.findall(r"\bAaI2c(WriteOn|ReadRegOn)\(", text))
            if src.name == "speaker.c":
                self.assertEqual(n, 2, src.name)
            elif src.name == "i2c.c":
                self.assertEqual(n, 4, src.name)  # two definitions, two codec wrappers
            else:
                self.assertEqual(n, 0, src.name)
        self.assertIn("return AaI2cWriteOn(Ctx, AA_MMIO_CODEC_I2C, Addr, Data, Len);", i2c)
        self.assertIn("return AaI2cReadRegOn(Ctx, AA_MMIO_CODEC_I2C, Addr, Reg, Data, Len);", i2c)
        self.assertNotIn("AA_MMIO_AMP_I2C", without_speaker_blocks((WIN / "src" / "i2c.c").read_text()))
        # one bring-up sequence for both controllers (revision, CTL_EN, divider, reset)
        init = body(i2c, "NTSTATUS AaI2cInitBus(")
        for needle in ("AA_I2C_REG_REV", "AaI2cCtlValue(", "AaI2cReset("):
            self.assertIn(needle, init)
        # review track A item 5 (F-C3): the role's own bus speed from the machine table
        self.assertIn("AaMachineI2cHz(Ctx->Machine, Role)", init)
        self.assertNotIn("hp_codec.i2c_bus_hz", init)
        self.assertIn("AaI2cInitBus(Ctx, AA_MMIO_CODEC_I2C, &Ctx->I2cCtl)", body(i2c, "NTSTATUS AaI2cInit("))
        self.assertIn("AaI2cInitBus(Ctx, AA_MMIO_AMP_I2C, &Ctx->AmpI2cCtl)", glue)
        # the adapter is handed only to the gated executor and the listed read
        self.assertEqual(len(re.findall(r"\bAmpBusWrite\b", glue)), 2)  # definition + the bus table
        self.assertEqual(len(re.findall(r"\bAmpBusRead\b", glue)), 2)
        self.assertEqual(len(re.findall(r"\bAmpBus\(Ctx\)", glue)),
                         glue.count("SsAmpExecute(") + glue.count("SsAmpRead(") + glue.count("SsB3Prepare(") +
                         glue.count("SsLeaseTest(") +
                         glue.count("SsReadBackBefore(") + glue.count("SsReadBackInit(") + glue.count("SsReadBackAfter("))
        # the amp bus exists only in the speaker build
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        self.assertNotIn("AmpI2cCtl", without_speaker_blocks(hdr))

    def test_amp_bus_touched_only_after_a_grant(self):
        # F-A2 (review track A item 2): no amp-bus access at D0 entry.  The adapter checks the grant fact
        # (SsAmpBusPowered: m1n1 grants only after its amp-bus power action ran cleanly, D6) under I2cLock for
        # every role, and brings I2C1 up there, lazily, once per D0 period; the codec's I2C3 stays the
        # codec's (AaI2cInit at D0Entry).
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)

        def body(text, sig):
            b = text[text.index(sig):]
            return b[:b.index("\n}\n")]

        ev = body(glue, "VOID AaSpeakerEvent(")
        self.assertNotIn("AaI2cInitBus", ev)
        self.assertNotIn("AmpI2cCtl", ev.split("AA_SE_D0_EXIT")[0])  # D0 entry touches no amp controller
        ok = body(glue, "static BOOLEAN AmpRoleOk(")
        self.assertLess(ok.index("SsAmpBusPowered(&Ctx->Spk)"), ok.index("Role == AA_MMIO_CODEC_I2C"))
        self.assertIn("AaI2cInitBus(Ctx, AA_MMIO_AMP_I2C, &Ctx->AmpI2cCtl)", ok)
        self.assertEqual(glue.count("AaI2cInitBus("), 1)
        for name in ("static int AmpBusWrite(", "static int AmpBusRead("):
            b = body(glue, name)
            self.assertLess(b.index("WdfWaitLockAcquire(Ctx->I2cLock, NULL);"), b.index("AmpRoleOk(Ctx, l->i2c_role)"))
        self.assertIn("int SsAmpBusPowered(const struct ss_ctx *ss);",
                      (ROOT / "drivers" / "audio" / "common" / "include" / "speaker_supervisor.h").read_text())

    def test_amp_read_back_in_the_stream_path(self):
        # C3 / F1 (first-sound review): the glue reads the amps back in the stream path through the supervisor:
        # before an action (latched baseline before ACTIVE, the stop read before SHUTDOWN), after it (ACTIVE),
        # and from the protection timer at most once a second; each read-back publishes SpkAmpRcpt (registers,
        # latched bits, model state), which the decoder prints.
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        drain = glue[glue.index("static VOID DrainLocked"):glue.index("static VOID SubmitLocked")]
        self.assertLess(drain.index("SsReadBackBefore(&Ctx->Spk, AmpBus(Ctx), a, now)"), drain.index("Execute(Ctx, a, now)"))
        self.assertLess(drain.index("SsActionDone("), drain.index("SsReadBackAfter(&Ctx->Spk, AmpBus(Ctx), a, now)"))
        timer = glue[glue.index("VOID AaSpeakerTimer"):glue.index("NTSTATUS AaSpeakerCreate")]
        self.assertIn("SsReadBackTick(&ctx->Spk, AmpBus(ctx), now)", timer)
        self.assertLess(timer.index("WdfWaitLockAcquire(ctx->SpkLock, NULL);"), timer.index("SsReadBackTick("))
        self.assertIn('L"SpkAmpRcpt"', glue)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertIn("$p.SpkAmpRcpt", ps)
        for word in ("SpkAmpRcpt v", "PLAY_CFG2", "PLAY_CFG0", "PWR_CTRL", "LAT_INT0", "LAT_INT1", "model sdz="):
            self.assertIn(word, ps)

    def test_b3_runs_under_the_speaker_lock(self):
        # F-B3 (review track A item 4): B3 runs with SpkLock held, so no timer tick, sense block or model event
        # can drive SDZ or the amps in the middle of it (a mutant without the lock survived every suite).
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        ev = glue[glue.index("VOID AaSpeakerEvent"):glue.index("VOID AaSpeakerPrepare")]
        call = ev.index("SsB3Prepare(&Ctx->Spk, AmpBus(Ctx), 1, &Ctx->SpkB3)")
        acq = ev.rfind("WdfWaitLockAcquire(Ctx->SpkLock, NULL);", 0, call)
        self.assertGreaterEqual(acq, 0)
        self.assertNotIn("WdfWaitLockRelease(Ctx->SpkLock);", ev[acq:call])
        self.assertLess(call, ev.index("WdfWaitLockRelease(Ctx->SpkLock);", call))
        self.assertLess(ev.index("Ctx->SpkB3Armed = FALSE;"), call)  # one-shot, consumed before any amp access

    def test_b3_receipt_judged_by_the_decoder_and_the_sheet(self):
        # Review track A item 7: the driver records what B3 reads; the receipt decoder compares every register to
        # its expected value (PASS/FAIL per register, then a verdict) - the values come from the TAS2770 backend
        # (page 0, the lock floor, shutdown with sense powered, the pulse's mute kept or reset to the default).
        # The sheet arms B3 with the model OFF (SpeakerProtection 0: the driver refuses to arm otherwise), lists the
        # same expectations, and deletes the one-shot switch after the run.
        codecs = (ROOT / "drivers" / "audio" / "common" / "include" / "apple_audio_codecs.h").read_text()

        def const(name):
            return int(re.search(r"#define " + name + r" (0x[0-9a-fA-F]+)u", codecs).group(1), 16)

        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        exp = re.search(r"\$B3Expect = @\{([^}]*)\}", ps).group(1)
        want = dict((k, int(v, 16)) for k, v in re.findall(r"(\w+) = (0x[0-9a-f]+)", exp))
        self.assertEqual(want, {"PAGE": 0x00, "PLAY_CFG2": const("TAS2770_DVC_LOCK_FLOOR"),
                                "PWR_CTRL": const("TAS2770_PWR_CTRL_SHUTDOWN"), "PULSE": const("TAS2770_DVC_MAX_ATTEN")})
        for word in ("PASS", "FAIL", "B3 verdict"):
            self.assertIn(word, ps)
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        s1 = sheet[sheet.index("## S1:"):sheet.index("## S-FS:")]
        # first-sound review C2: the first-sound sheet (ceiling-only, no sense) is preregistered
        fs = sheet[sheet.index("## S-FS: first sound at S without sense"):sheet.index("## S-RCPT:")]
        for word in ("/p:AaSpeakerProtection=true /p:AaSpkStage=S", "`SpeakerProtection` = 1", "**\"Stop\"**",
                     "lowest non-muted step", "One step to S", "PLAY_CFG2 **0x3c**", "PLAY_CFG0 **0x0a**",
                     "SpkAmpRcpt", "stays an assumption until the sense capture exists", "**Rollback:**", "EXP2758",
                     "AddStep` = 302"):
            self.assertIn(word, fs)
        self.assertIn("`SpeakerProtection` = 0", s1)
        self.assertNotIn("`SpeakerProtection` = 1", s1)
        self.assertIn("`SpeakerB3Prepare` = 1", s1)
        for word in ("PAGE = 0x00", "PLAY_CFG2 = 0xc8", "PWR_CTRL = 0x02", "0xc9", "Remove-ItemProperty", "B3 verdict"):
            self.assertIn(word, s1)

    def test_b3_prepare_without_run_trigger(self):
        # B3 trigger (flag build): a device-key switch SpeakerB3Prepare, default 0 (absent: no INF line), read at
        # PrepareHardware, run once at the next D0 entry after the amp buses are up, only with the speaker model
        # off; SsB3Prepare does the sequence; its receipt SpkB3Rcpt is written and decoded.
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        prep = glue[glue.index("VOID AaSpeakerPrepare"):glue.index("VOID AaSpeakerGuardReceipt")]
        self.assertIn('L"SpeakerB3Prepare"', prep)
        self.assertIn("Ctx->SpkB3Armed = (b3 == 1u && on != 1u) ? TRUE : FALSE;", prep)
        ev = glue[glue.index("VOID AaSpeakerEvent"):glue.index("VOID AaSpeakerPrepare")]
        self.assertIn("SsB3Prepare(&Ctx->Spk, AmpBus(Ctx), 1, &Ctx->SpkB3)", ev)
        self.assertNotIn("AaI2cInitBus", ev)  # F-A2: the amp buses come up inside the adapter, after a grant
        self.assertIn("Ctx->SpkB3Armed = FALSE;", ev)
        self.assertIn('L"SpkB3Rcpt"', glue)
        inf = (WIN / "AppleAudio.inf").read_text()
        self.assertNotIn("SpeakerB3Prepare", inf)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertIn("$p.SpkB3Rcpt", ps)

    def test_link_bring_up_waits_for_sdz_low(self):
        # F7: the glue asks the supervisor before any link bring-up (FSM_PREPARE / FSM_START / SENSE_START): never
        # while FAULT is latched, never within one m1n1 drop bound after the model's lease belief ran out.
        glue = re.sub(r"/\*.*?\*/", "", SPEAKER_GLUE.read_text(), flags=re.S)
        ex = glue[glue.index("static BOOLEAN Execute("):]
        ex = ex[:ex.index("\n}\n")]
        start = ex[ex.index("case AA_SA_FSM_PREPARE:"):]
        start = start[:start.index("break;")]
        self.assertIn("case AA_SA_FSM_START:", start)
        self.assertIn("case AA_SA_SENSE_START:", start)
        self.assertLess(start.index("SsLinkAllowed(&Ctx->Spk, Now)"), start.index("LinkAction(Ctx, A.kind)"))

    def test_decoder_does_not_judge_the_ring(self):
        # EXP3314: its limit took hum for repeated data (REPEATS for the good run 2, NOTHING REPEATS for run 4).  One judge
        # only: tools/audio/ring_pattern.py, on the raw receipts.
        ps = (ROOT / "drivers/audio/windows/scripts/d0-receipt-decode.ps1").read_text()
        self.assertNotIn("REPEATS", ps)
        self.assertNotIn("detection limit", ps)
        self.assertIn("SpkRingRcpt v1 capture=", ps)
        self.assertIn("judge: tools/audio/ring_pattern.py", ps)

    def test_first_sound_sheet(self):
        # Order of the acting architect 2026-12-25: silent proof twice, regression, then -80 dB; every audible step needs
        # Pavel's own yes for that step, nothing above -30 dB.  The addresses are the machine table's.
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        sec = sheet[sheet.index("## S-FIRST:"):sheet.index("## S-LADDER:")]
        dma = json.loads((ROOT / "config" / "j313-audio.json").read_text())["dma"]
        base = int(dma["iova_base"], 16)
        for word in ("0.1.12.29", "`stage=1`", "`ceilingCdB=-3000`", "`muted=1`", "`appliedCdB=-10000`", "WORDS CORRECT",
                     "NOTHING REPEATS", "S-DART VERDICT: NO FAULT", "AA_SENSE_LEVEL_DB=-100", "AA_SENSE_LEVEL_DB=-80",
                     "Pavel's own yes", "never above -30 dB", "0.15 to 0.27", "1.48 to 2.95", "jack empty",
                     f"0x{base + 0x100000:x}", f"0x{base:x}", f"0x{base + 0x80000:x}", f"0x{base + 0x180000:x}"):
            self.assertIn(word, sec)
        for word in ("**Before** the install and before **every** restart", "The Windows sound scheme stays as it is", "or a STALE receipt: stop",
                     "Above 29 LSB rms", "headset off the ears", "`AaSpkSense=diagnostic`", "No `evidence` build"):
            self.assertIn(word, sec)  # conditions of the review of 0350c7ab3
        self.assertEqual(sec.count("0x200000"), 1)  # only as the old, wrong address
        ladder = sheet[sheet.index("## S-LADDER:"):]
        for old in ("comes up at **-30 dB** by default", "After each restart the endpoint is back at -30 dB",
                    "After a restart the driver starts at -30 dB"):
            self.assertNotIn(old, ladder)
        for step in ("-60 dB", "-40 dB", "-30 dB"):  # each louder step is named and has its own yes
            self.assertRegex(sec, rf"(?m)^\| \d \| {step}.*\| own yes \|$")

    def test_harmonics_sheet(self):
        # After EXP3318, step 2: what separates the amplifier from its V sense.  Limits stated before the run, every audible
        # run with Pavel's own yes, nothing louder than -60 dB; the numbers follow from the level and the tool's own rule.
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        sec = sheet[sheet.index("## S-HARM:"):sheet.index("## S-LADDER:")]
        runs = re.findall(r"(?m)^\| (\d) \| -(\d+) dB \| `(\w+) 60` \| -(\d+) \| 0x(\w\w) \|.*\| own yes \|$", sec)
        self.assertEqual([(r[0], r[2]) for r in runs], [("1", "tone"), ("2", "tone"), ("3", "ltone"), ("4", "rtone")])
        for _, db, _, cdb, code in runs:
            self.assertGreaterEqual(int(db), 60)
            self.assertEqual((int(cdb), int(code, 16)), (100 * int(db), 2 * int(db)))
        full = 6.31 * math.sqrt(2) / 14 * 32768  # LSB peak of a full-scale tone at 0 dB
        for db, tone, lim in ((70, "6.6", "0.066"), (60, "20.9", "0.21")):
            self.assertAlmostEqual(full * 10 ** (-db / 20), float(tone), delta=0.05)
            self.assertAlmostEqual(0.01 * full * 10 ** (-db / 20), float(lim), delta=0.002)
            self.assertIn(f"1 % of the tone: {lim}", sec)
        tool = (ROOT / "tools" / "audio" / "sense_harmonics.py").read_text()
        for verdict in ("IN THE OUTPUT", "ONLY IN THE V SENSE", "UNCLEAR", "CLEAN"):
            self.assertIn(f"| {verdict} |", sec)
            self.assertIn(f'"{verdict}"', tool)
        for word in ("Pavel's own yes for that run", "Silent first", "nothing louder than -60 dB", "never believe a V lower than the one we sent",
                     "17.6 %", "the weaker verdict", "does not mean that the fault is gone", "read back", "sent V squared over the coil resistance",
                     "never per sample", "-40 dB stays closed until"):
            self.assertIn(word, sec.replace("**", ""))

    def test_no_switch_moves_the_speaker_ring(self):
        # The test switches of 0.1.12.28 are gone after EXP3314: no registry value decides about a device address.
        for f in sorted((ROOT / "drivers" / "audio").rglob("*")):
            if f.suffix in (".c", ".h", ".vcxproj", ".inf", ".ps1"):
                self.assertNotRegex(f.read_text(), "SpeakerDartPlace|SpeakerDartFlushAll|AA_SPK_DART_TEST", f.name)

    def test_speaker_stage_ceiling_build_property(self):
        # D8: one build property picks the loudest volume code the gate passes; default = the floor; S only with
        # /p:AaSpkStage=S in the speaker build; the header refuses anything louder than S and the host-only switch
        # in a kernel build.
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("<AaSpkStage Condition=\"'$(AaSpkStage)' == ''\">floor</AaSpkStage>", proj)
        self.assertIn("<AaSpkStageDefines Condition=\"'$(AaSpeakerProtection)' == 'true' And '$(AaSpkStage)' == 'S'\">"
                      "AA_SPK_STAGE_S=1;</AaSpkStageDefines>", proj)
        self.assertEqual(proj.count("AA_SPK_STAGE_S=1"), 1)
        self.assertIn("$(AaSpeakerDefines)$(AaSdzL7Defines)$(AaSpkStageDefines)$(AaSpkSenseDefines)$(AaSpkGuardTestDefines)%(PreprocessorDefinitions)", proj)
        self.assertNotIn("AA_SPK_STAGE_TEST_UNCAPPED", proj)
        # the silent stage: unattended checks with the amps on; the volume cannot leave the lowest step
        self.assertIn("<AaSpkStageDefines Condition=\"'$(AaSpeakerProtection)' == 'true' And '$(AaSpkStage)' == 'silent'\">"
                      "AA_SPK_STAGE_SILENT=1;</AaSpkStageDefines>", proj)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertEqual(ps.count("function StageName("), 1)
        self.assertIn("2 { 'silent' }", ps)
        self.assertNotIn("$stage -ne 1", ps)  # the amps' volume rule knows all three stages
        hdr = (ROOT / "drivers" / "audio" / "common" / "include" / "speaker_stage.h").read_text()
        self.assertIn('#error "speaker stage ceiling louder than S', hdr)
        self.assertIn('#error "AA_SPK_STAGE_TEST_UNCAPPED is a host-test switch"', hdr)
        for f in SOURCES + list((WIN / "include").glob("*.h")):
            self.assertNotIn("AA_SPK_STAGE_TEST_UNCAPPED", f.read_text(), f.name)

    def test_guard_test_switches(self):
        # Checkpoints 2 and 3: a build property, off by default, only with the silent ceiling; one registry value,
        # deleted before it is used (no arm when the delete fails); the lease test only with the speaker model off,
        # the clock test only with it on; every line of it behind the define.
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("<AaSpkGuardTest Condition=\"'$(AaSpkGuardTest)' == ''\">false</AaSpkGuardTest>", proj)
        self.assertIn("<AaSpkGuardTestDefines Condition=\"'$(AaSpeakerProtection)' == 'true' And '$(AaSpkStage)' == "
                      "'silent' And '$(AaSpkGuardTest)' == 'true'\">AA_SPK_GUARD_TEST=1;</AaSpkGuardTestDefines>", proj)
        self.assertEqual(proj.count("AA_SPK_GUARD_TEST=1"), 1)
        glue = SPEAKER_GLUE.read_text()
        arm = glue[glue.index("static ULONG GuardTestTake("):]
        arm = arm[:arm.index("\n}\n")]
        self.assertIn('L"SpeakerGuardTest"', arm)
        self.assertLess(arm.index("WdfRegistryQueryULong"), arm.index("WdfRegistryRemoveValue"))
        self.assertIn("if (!NT_SUCCESS(WdfRegistryRemoveValue(key, &vTest)))", arm)
        # the delete is on disk before the test runs: a crash must not bring the value back
        self.assertIn("else if (!NT_SUCCESS(ZwFlushKey(WdfRegistryWdmGetHandle(key))))\n        v = 0;", arm)
        self.assertLess(arm.index("WdfRegistryRemoveValue"), arm.index("ZwFlushKey"))
        self.assertIn("Ctx->SpkGtLease = (gt == SS_GT_LEASE && on != 1u && b3 != 1u)", glue)
        self.assertIn("Ctx->SpkGtClock = (gt == SS_GT_CLOCK && on == 1u)", glue)
        self.assertEqual(glue.count("SsLeaseTest("), 1)
        self.assertEqual(glue.count("SsClockTest("), 1)
        for word in ("GuardTestTake", "SpkGtLease", "SpkGtClock", "SsLeaseTest", "SsClockTest", "SpeakerGuardTest"):
            depth, inside = 0, []
            for line in glue.splitlines():
                if line.startswith("#if"):
                    inside.append("AA_SPK_GUARD_TEST" in line)
                elif line.startswith("#endif"):
                    inside.pop()
                elif word in line:
                    self.assertTrue(any(inside), line)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertIn("$p.SpkGuardTestRcpt", ps)
        self.assertIn("'GUARD TEST VERDICT: '", ps)
        # a real amplifier fault in any sample fails the verdict (review condition B)
        self.assertIn("-band 0x03", ps[ps.index("$p.SpkGuardTestRcpt"):])
        self.assertIn("-band 0x0e", ps[ps.index("$p.SpkGuardTestRcpt"):])
        self.assertIn("'AMP_FAULT', 'LOOK_LOST'", ps)
        self.assertNotIn("SpeakerGuardTest", (WIN / "AppleAudio.inf").read_text())

    def test_speaker_lock_bound_never_looser_than_asahi(self):
        # Architect 2026-11-17: lock_timeout + the driver protection timer <= 250 ms (Asahi's lock).
        import json
        sup = (ROOT / "drivers" / "audio" / "common" / "include" / "speaker_supervisor.h").read_text()
        tick = int(re.search(r"#define SS_TICK_MS (\d+)u", sup).group(1))
        self.assertIn("WDF_REL_TIMEOUT_IN_MS(SS_TICK_MS)", SPEAKER_GLUE.read_text())
        for cfg in sorted((ROOT / "config").glob("*-audio.json")):
            prot = json.loads(cfg.read_text())["speakers"]["protection"]
            self.assertLessEqual(prot["lock_timeout_ms"] + tick, 250, cfg.name)
            self.assertIn("lock_timeout_source", prot)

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
        # no speaker circuit can exist in the default build (stage 3 adds none yet either).
        text = "\n".join(without_speaker_blocks(s.read_text()) for s in SOURCES if s != SPEAKER_GLUE)
        self.assertNotIn("AcxCircuitCreate", SPEAKER_GLUE.read_text())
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

    def _hp(self):
        return (WIN / "src" / "headphone.c").read_text()

    def _section(self, text, start, end):
        return text[text.index(start):text.index(end)]

    def test_mixer_leaves_mute_only_by_ramp_in_render_run(self):
        # Regression: the mixer was pinned at mute (no ACX volume element cleared `Muted`),
        # so H2 would have been silent; and nothing ramped.  Rules now:
        hp = self._hp()
        srcs = "\n".join(p.read_text() for p in SOURCES)
        self.assertNotIn("Muted", srcs)
        self.assertNotIn("mixer_reg(", srcs.replace("plan_mixer_ramp", ""))  # only the ramp plan writes the mixer
        self.assertEqual(hp.count("MixerRamp(Ctx, CS42L83_MIXER_MUTE_DB, HpTargetDb(Ctx)"), 1)
        start = self._section(hp, "static NTSTATUS HwStart", "static VOID Receipt")
        self.assertLess(start.index("AaMcaPlanTxRun"), start.index("HpTargetDb(Ctx)"))  # after data flows
        self.assertIn("!rx", start[start.index("HpTargetDb") - 120:start.index("HpTargetDb")])
        stop = self._section(hp, "static VOID HwStop", "static NTSTATUS HwStart")
        self.assertLess(stop.index("AaHeadphoneMixerMute"), stop.index("AaMcaPlanTxStop"))  # mute first
        link = self._section(hp, "static NTSTATUS LinkAcquire", "static VOID LinkRelease")
        self.assertLess(link.index("AaHeadphoneMixerMute"), link.index("plan_unmute"))  # mute before HP power
        self.assertIn("hp_max_db", hp)
        probe = self._section(hp, "NTSTATUS AaHeadphoneProbe", "/* ---------------------------------------------------------------- link")
        self.assertLess(probe.index("plan_init"), probe.index("AaHeadphoneMixerMute(Ctx)"))
        # The only path to START is the model executor (the model issues it only with IRQ + mapped DMA).
        self.assertEqual(hp.count("HwStart(Ctx, dir)"), 1)
        execute = self._section(hp, "static NTSTATUS Execute", "/* LinkLock held: executes the model")
        self.assertIn("case AA_MA_FSM_START:\n        return HwStart(Ctx, dir);", execute)

    def test_packet_sequence_and_dpc_race(self):
        hp = self._hp()
        ad = (WIN / "src" / "admac.c").read_text()
        # Regression: Pause -> Run reset the ACX packet counter to 0.
        self.assertNotIn("CompletedPackets = 0", ad)
        self.assertEqual("\n".join(p.read_text() for p in SOURCES).count("CompletedPackets = 0"), 1)
        self.assertIn("Kind == AA_ME_PREPARE && Ctx->Model.d[Dir].fsm.acx == AA_ACX_STOP", hp)
        self.assertIn("AdPushDescriptor(Ctx, S, AaRtPacketIndex(S->CompletedPackets))", ad)
        # Regression: Running was set before the descriptors were pushed, outside the lock.
        start = self._section(hp, "static NTSTATUS HwStart", "static VOID Receipt")
        locked = start[start.index("WdfSpinLockAcquire"):start.index("WdfSpinLockRelease")]
        self.assertIn("AaAdmacStart(Ctx, s)", locked)
        self.assertIn("s->Running = NT_SUCCESS(status)", locked)
        stop = self._section(hp, "static VOID HwStop", "static NTSTATUS HwStart")
        self.assertLess(stop.index("s->Running = FALSE"), stop.index("AaAdmacStop"))

    def test_every_callback_is_a_model_event(self):
        # 0.1.9.0: PnP/power/ACX/work-item callbacks only submit model events; the
        # executor is the only place that touches stream hardware, the DART or packet memory.
        dev = (WIN / "src" / "device.c").read_text()
        circ = (WIN / "src" / "circuit.c").read_text()
        hp = self._hp()
        for cb, ev in (("NTSTATUS AaEvtD0Entry(", "AA_ME_D0_ENTRY"),
                       ("NTSTATUS AaEvtD0EntryPostInterruptsEnabled", "AA_ME_POST_IRQ"),
                       ("NTSTATUS AaEvtD0ExitPreInterruptsDisabled", "AA_ME_PRE_IRQ"),
                       ("NTSTATUS AaEvtD0Exit(", "AA_ME_D0_EXIT"),
                       ("NTSTATUS AaEvtReleaseHardware", "AA_ME_RELEASE_HW")):
            body = dev[dev.index(cb):]
            body = body[:body.index("\n}\n")]
            self.assertIn("AaModelSubmit(", body, cb)
            self.assertIn(ev, body, cb)
        self.assertIn("status = AaModelSubmit(ctx, AA_ME_PREPARE_HW", dev)
        for gone in ("AaHeadphoneProbe", "AaDartSuspend", "AaDartEnable", "AaDmaMap", "AaDmaUnmap",
                     "HwStart", "HwStop", "LinkAcquire"):
            self.assertNotIn(gone, dev, gone)
        for cb, ev in (("static NTSTATUS AaEvtStreamPrepareHardware", "AA_ME_PREPARE"),
                       ("static NTSTATUS AaEvtStreamReleaseHardware", "AA_ME_RELEASE"),
                       ("static NTSTATUS AaEvtStreamRun", "AA_ME_RUN"),
                       ("static NTSTATUS AaEvtStreamPause", "AA_ME_PAUSE"),
                       ("static VOID AaEvtFreeRtPackets", "AA_ME_FREE"),
                       ("static NTSTATUS AaEvtAllocateRtPackets", "AA_ME_ALLOC"),
                       ("static VOID AaEvtStreamCleanup", "AA_ME_CLEANUP")):
            body = circ[circ.index(cb):]
            body = body[:body.index("\n}\n")]
            self.assertIn("AaModelSubmit(", body, cb)
            self.assertIn(ev, body, cb)
        self.assertIn("AaModelSubmit(dev, AA_ME_CREATE, dir, id)", circ)
        # X2: DART map/unmap and packet memory only inside the executor (LinkLock held).
        execute = self._section(hp, "static NTSTATUS Execute", "/* LinkLock held: executes the model")
        self.assertIn("AaDmaMap(Ctx,", execute)
        self.assertEqual(hp.count("AaDmaMap("), 1)
        self.assertNotIn("AaDmaMap(", circ)
        self.assertEqual(circ.count("AaDmaUnmap(Ctx, b, FALSE)"), 1)  # bookkeeping inside PK_FREE
        self.assertNotIn("AaPacketsAllocate(", circ.replace("NTSTATUS AaPacketsAllocate(", ""))
        self.assertNotIn("AaPacketsFree(", circ.replace("VOID AaPacketsFree(", "").replace("AaPacketsFree(Ctx, Dir); /* the model", ""))
        for act in ("AA_MA_PK_ALLOC", "AA_MA_PK_FREE", "AA_MA_MAP", "AA_MA_UNMAP", "AA_MA_DART_ENABLE",
                    "AA_MA_DART_DISABLE", "AA_MA_DART_FREE", "AA_MA_PROBE", "AA_MA_RES_UNMAP",
                    "AA_MA_RECEIPT_RESTORE"):
            self.assertIn("case " + act + ":", execute, act)
        submit = self._section(hp, "NTSTATUS AaModelSubmit", "/* Passive follow-up of an ADMAC")
        self.assertLess(submit.index("WdfWaitLockAcquire(Ctx->LinkLock"), submit.index("ModelEventLocked"))
        # A taken DPC fault is drained and the event resubmitted (model returns 1).
        locked = self._section(hp, "static NTSTATUS ModelEventLocked", "/* The one entry point")
        self.assertLess(locked.index("TakeDpcFaults(Ctx)"), locked.index("AaModelEvent(&Ctx->Model, &e)"))
        self.assertIn("== 1 && guard++ < 4)\n        (VOID)Drain(Ctx);", locked)

    def test_review_x1_work_items_flushed_before_teardown(self):
        dev = (WIN / "src" / "device.c").read_text()
        for cb, ev in (("NTSTATUS AaEvtD0Exit(", "AA_ME_D0_EXIT"), ("NTSTATUS AaEvtReleaseHardware", "AA_ME_RELEASE_HW")):
            body = dev[dev.index(cb):]
            body = body[:body.index("\n}\n")]
            self.assertLess(body.index("WdfWorkItemFlush(ctx->CleanupWork)"), body.index(ev), cb)
            self.assertLess(body.index("WdfWorkItemFlush(ctx->FaultWork)"), body.index(ev), cb)
            self.assertNotIn("LinkLock", body)  # flush without the lock the work items take

    def test_review_0160_dx_keeps_streams_and_mappings(self):
        # Tables freed only at ReleaseHardware (model DART_FREE); Dx only disables translation.
        dart = (WIN / "src" / "dart.c").read_text()
        susp = self._section(dart, "VOID AaDartSuspend", "/* Model action DART_FREE")
        self.assertNotIn("MmFreeContiguousMemory", susp)
        self.assertNotIn("RtlZeroMemory", susp)
        srcs = "\n".join(p.read_text() for p in SOURCES)
        for gone in ("ResumeRunning", "LinkSuspended", "->Prepared", ".Prepared", "Fsm[", "AaStreamEvent",
                     "AaDartResume", "AaDartShutdown"):
            self.assertNotIn(gone, srcs, gone)
        drv = (WIN / "src" / "driver.c").read_text()
        self.assertIn("pnp.EvtDeviceD0EntryPostInterruptsEnabled = AaEvtD0EntryPostInterruptsEnabled;", drv)
        self.assertIn("pnp.EvtDeviceD0ExitPreInterruptsDisabled = AaEvtD0ExitPreInterruptsDisabled;", drv)
        self.assertIn("AaModelInit(&ctx->Model);", drv)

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
        # (role-generic since track A F3: the codec wrappers pass AA_MMIO_CODEC_I2C)
        self.assertEqual(i2c.count("!Ctx->Mem[Role].Virtual)\n        return STATUS_DEVICE_NOT_READY"), 2)

    def test_review_0160_stream_slot_owned_until_cleanup(self):
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("attr.EvtCleanupCallback = AaEvtStreamCleanup;", circ)
        rel = self._section(circ, "static NTSTATUS AaEvtStreamReleaseHardware", "static NTSTATUS AaEvtStreamRun")
        self.assertNotIn("Stream = NULL", rel)
        clean = self._section(circ, "static VOID AaEvtStreamCleanup", "VOID AaCleanupWork")
        self.assertIn("KeGetCurrentIrql() == PASSIVE_LEVEL", clean)
        self.assertIn("WdfWorkItemEnqueue(dev->CleanupWork)", clean)
        work = circ[circ.index("VOID AaCleanupWork"):]
        self.assertIn("AaModelSubmit(dev, AA_ME_CLEANUP", work)

    def test_review_0160_admac_error_stops_muted_and_counts(self):
        ad = (WIN / "src" / "admac.c").read_text()
        self.assertIn("InterlockedOr(&S->ErrPending", ad)
        fault = self._section(ad, "static BOOLEAN AdFault", "/* Drain one report")
        for needle in ("S->Running = FALSE", "S->Faulted = TRUE", "S->AdmacErrors++", "AaAdmacStop(Ctx, S)"):
            self.assertIn(needle, fault)
        self.assertIn("WdfWorkItemEnqueue(ctx->FaultWork)", ad)
        hp = self._hp()
        work = hp[hp.index("VOID AaFaultWork"):]
        self.assertIn("AaModelSubmit(ctx, AA_ME_FAULT_WORK", work)
        self.assertIn('L"AdmacErrTx"', work)
        take = self._section(hp, "static VOID TakeDpcFaults", "/* LinkLock held.  One event")
        self.assertIn("AA_ME_DPC_FAULT", take)

    def test_review_0170_hsdetect_only_without_prepared_capture(self):
        hp = self._hp()
        self.assertIn("Ctx->JackInserted && AaModelHsDetectAllowed(&Ctx->Model)", hp)
        self.assertEqual(hp.count("HsDetect(Ctx);"), 1)
        probe = self._section(hp, "NTSTATUS AaHeadphoneProbe", "/* ---------------------------------------------------------------- link")
        self.assertIn("JackUpdateLocked(Ctx)", probe)  # PROBE runs under LinkLock: no self-deadlock
        reader = self._section(hp, "static VOID AaJackRead", "/*\n * Jack poll timer")
        self.assertIn("Ctx->Model.res && Ctx->Model.hw_ok", reader)  # no codec access outside D0

    def test_h3_receipts_exist(self):
        # AUDIO-H3 reads these: per-event counts (PostInterruptsEnabled per D0 entry), model
        # state bytes, deferred-cleanup count (cleanup IRQL).
        hp = self._hp()
        for v in ("ModelEvents", "ModelState", "CleanupDeferred"):
            self.assertIn('L"%s"' % v, hp)
        submit = self._section(hp, "NTSTATUS AaModelSubmit", "/* Passive follow-up of an ADMAC")
        self.assertIn("ModelReceiptLocked(Ctx)", submit)
        self.assertIn("AA_ME_POST_IRQ", submit)
        circ = (WIN / "src" / "circuit.c").read_text()
        clean = self._section(circ, "static VOID AaEvtStreamCleanup", "VOID AaCleanupWork")
        self.assertIn("InterlockedIncrement(&dev->CleanupDeferred)", clean)

    def test_failed_restore_writes_a_receipt(self):
        hp = self._hp()
        execute = self._section(hp, "static NTSTATUS Execute", "/* LinkLock held: executes the model")
        rec = execute[execute.index("case AA_MA_RECEIPT_RESTORE:"):]
        self.assertIn("vRestTx", rec[:300])
        self.assertIn('L"RestoreFailTx"', hp)
        self.assertIn('L"RestoreFailRx"', hp)

    def test_format_constants_have_one_source(self):
        srcs = "\n".join(p.read_text() for p in SOURCES)
        self.assertIn("AaAdmacFifoBytes(AA_HP_CONTAINER_BYTES)", srcs)
        self.assertIn("AaAdmacPlanChannelSetup(ch, AA_HP_CONTAINER_BYTES, AA_HP_CHANNELS", srcs)
        self.assertNotRegex(srcs, r"0x30u \* 4u|nChannels = 2;|wBitsPerSample = 32;|plan_configure\(sclk, Rate, 2, 4")

    def test_dma_length_is_the_acx_packet_size(self):
        # Regression: descriptors and positions used the 16 KiB-rounded allocation.
        ad = (WIN / "src" / "admac.c").read_text()
        # EXP2739: the length is the DMA chunk of the ACX packet layout (AaRtChunkBytes / AaRtDescriptor):
        # the packet for event-driven streams, half of the single packet for timer-driven ones.
        self.assertIn("AaAdmacDescriptor(S->Packets[buf].Iova + off, S->ChunkBytes, words)", ad)
        self.assertIn("(SIZE_T)off + S->ChunkBytes > S->Packets[buf].Bytes", ad)
        self.assertNotIn(".Bytes, words)", ad)
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("AaRtChunkBytes(PacketCount, PacketSize, AA_FRAME_BYTES", circ)
        # 0.1.12.10: the position is the residue position over the chunk (AaRtPositionBytes), in frames.
        self.assertIn("AaRtPositionBytes(&S->PosState, S->CompletedPackets, S->ChunkBytes, AA_RT_RING_PACKETS", ad)
        self.assertIn("frames = bytes / AA_FRAME_BYTES;", ad)
        self.assertNotIn("Packets[0].Bytes / AA_FRAME_BYTES", circ)
        dart = (WIN / "src" / "dart.c").read_text()
        self.assertIn("AaRtIovaOffset(Dir, Index,", dart)

    def test_residue_position_and_receipts(self):
        # 0.1.12.10 (browser stutter, 26.67 ms chunk steps): the presentation position comes from the ADMAC residue,
        # read ring/residue/ring/residue under StreamLock with the QPC at the read; the completion QPC is the ISR's.
        ad = (WIN / "src" / "admac.c").read_text()
        circ = (WIN / "src" / "circuit.c").read_text()
        hp = (WIN / "src" / "headphone.c").read_text()
        drv = (WIN / "src" / "driver.c").read_text()
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        pos = ad[ad.index("VOID AaAdmacPosition("):]
        pos = pos[:pos.index("\n}\n")]
        reads = [pos.index(x) for x in (
            "r.ring1 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch)))",
            "r.res1 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_RESIDUE(ch)))",
            "r.ring2 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_REPORT_RING(ch)))",
            "r.res2 = READ_REGISTER_ULONG(AdReg(Ctx, AA_ADMAC_REG_RESIDUE(ch)))",
            "now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart")]
        self.assertEqual(reads, sorted(reads))
        get = circ[circ.index("static NTSTATUS AaEvtGetPresentationPosition("):]
        get = get[:get.index("\n}\n")]
        self.assertIn("WdfSpinLockAcquire(dev->StreamLock);", get)
        self.assertIn("AaAdmacPosition(dev, StrmOf(Stream), PositionInBlocks, QpcPosition);", get)
        self.assertNotIn("AaRtPositionFrames", get)
        # ISR stamps the completion; the DPC uses it for LastCompletionQpc and the packet notification.
        ack = ad[ad.index("static BOOLEAN AdAck("):]
        ack = ack[:ack.index("\n}\n")]
        self.assertIn("InterlockedExchange64(&S->IsrQpc, KeQueryPerformanceCounter(NULL).QuadPart)", ack)
        self.assertIn("S->LastCompletionQpc = stamp;", ad)
        self.assertIn("AcxRtStreamNotifyPacketComplete(S->Stream, S->CompletedPackets - 1, stamp)", ad)
        # Reset with the packet numbering (Prepare), restart hold at every Run before the DMA starts.
        self.assertIn("AaPosReset(&Ctx->Strm[Dir]);", hp)
        self.assertLess(hp.index("AaPosOnRun(Ctx, s);"), hp.index("status = AaAdmacStart(Ctx, s);"))
        # Receipts: PosRcptTx/Rx copied under the lock, written with StreamRcpt; stale probes read only.
        self.assertIn('L"PosRcptTx"', drv)
        self.assertIn('L"PosRcptRx"', drv)
        self.assertIn("RtlCopyMemory(pos, &Ctx->Strm[Dir].Pos, sizeof(*pos));", drv)
        stale = ad[ad.index("static VOID AdStaleProbe("):]
        stale = stale[:stale.index("\n}\n")]
        self.assertNotRegex(stale, r"w\[[01]\]\s*=[^=]")
        for f in ("ZeroAdvance", "MaxStepFrames", "MaxGapUs", "PathCount[5]", "MaxIsrToDpcUs", "StaleChunks",
                  "PerSec[AA_POS_SECONDS_N]", "Ring[AA_POS_RING_N]", "StaleFullChunks", "FirstZeroAdvanceUs",
                  "ChunkWhileRunning", "LivePublishes"):
            self.assertIn(f, hdr)
        self.assertIn("C_ASSERT(sizeof(AA_POS_RECEIPT) == 1280);", hdr)

    def test_stale_full_rule_and_live_receipts(self):
        # EXP2748: partial probe equality is the engine's rewrite boundary under the residue position (no repeat heard);
        # only a whole chunk equal to the previous lap with varying content counts as a missed write.
        ad = (WIN / "src" / "admac.c").read_text()
        self.assertIn("if (stale == AA_STALE_PROBES && !constant) {", ad)
        # Live publication: the passive jack poll timer writes the running streams' receipts every second.
        hp = (WIN / "src" / "headphone.c").read_text()
        poll = hp[hp.index("VOID AaJackPollTimer("):]
        poll = poll[:poll.index("\n}\n")]
        self.assertIn("if (++ctx->LiveTick % 2u == 0) {", poll)
        self.assertIn("AaStreamReceiptWrite(ctx, (enum aa_rt_dir)d);", poll)
        self.assertLess(poll.index("WdfSpinLockRelease(ctx->StreamLock);"), poll.index("AaStreamReceiptWrite(ctx,"))

    def test_dart_ownership_fails_closed(self):
        dart = (WIN / "src" / "dart.c").read_text()
        self.assertIn("AaDartLocked(READ_REGISTER_ULONG(DartReg(Ctx, AA_DART_REG_CONFIG)))", dart)
        self.assertIn("AaDmaRangeAllowed(", dart)
        self.assertIn("ram_identity_base", dart)
        self.assertNotIn("BYPASS", dart.replace("never set to bypass", ""))
        self.assertIn("case AA_MA_DART_FREE:", (WIN / "src" / "headphone.c").read_text())
        # only the plan builders write DART registers (offsets checked in the C tests)
        self.assertEqual(dart.count("WRITE_REGISTER_ULONG"), 0)

    def test_resources_are_validated_against_the_generated_contract(self):
        device = (WIN / "src" / "device.c").read_text()
        # Every memory descriptor is compared with the generated machine table (common
        # AaMachineMemAccept, host-tested in apple_audio_core_test.c TestOptionalMmio).
        self.assertIn("AaMachineMemAccept(ctx->Machine, seen,", device)
        machine = (ROOT / "drivers" / "audio" / "common" / "src" / "apple_audio_machine.c").read_text()
        self.assertIn("m->mmio[role].base == base && m->mmio[role].size == length", machine)
        self.assertIn("AaMachineFind(", device)
        self.assertIn("STATUS_DEVICE_CONFIGURATION_ERROR", device)
        hw = (WIN / "src" / "hw_exec.c").read_text()
        self.assertIn("offset + 4 > Ctx->Mem[mem].Length", hw)

    def test_optional_ranges_are_mapped_never_touched(self):
        # P1/P2: the AmpBus and SpeakerPrereq ACPI variants add the left amp's I2C bus and the m1n1
        # SDZ guard page.  The driver identifies every _CRS memory range by its exact base and size
        # (any order, each role once), requires the six, accepts any subset of the machine's optional
        # roles, maps every accepted range and never accesses an optional one: no source names those
        # roles outside the speaker build.  0.1.12.10 (installed) refuses any seventh range
        # ("mem >= AA_MEM_COUNT"), so neither variant may be paired with it.
        device = (WIN / "src" / "device.c").read_text()
        prep = device[device.index("NTSTATUS AaEvtPrepareHardware("):device.index("VOID AaUnmapResources(")]
        unmap = device[device.index("VOID AaUnmapResources("):device.index("NTSTATUS AaEvtReleaseHardware(")]
        self.assertIn("int role = AaMachineMemAccept(ctx->Machine, seen,", prep)
        self.assertIn("if (role < 0)\n                return STATUS_DEVICE_CONFIGURATION_ERROR;", prep)
        self.assertIn("ctx->Mem[role].Physical = d->u.Memory.Start;", prep)
        self.assertIn("!AaMachineMemSetOk(ctx->Machine, seen)", prep)
        self.assertNotIn("AA_MEM_COUNT", prep)  # no count or index rule left
        self.assertIn("for (i = 0; i < AA_MEM_MAX; i++) {\n        if (!(seen & (1u << i)))\n            continue;", prep)
        self.assertIn("for (i = 0; i < AA_MEM_MAX; i++)", unmap)  # unmap every slot that was mapped
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        self.assertIn("#define AA_MEM_COUNT AA_MMIO_COUNT", hdr)  # required ranges unchanged
        self.assertIn("#define AA_MEM_MAX AA_MMIO_MAX", hdr)
        self.assertIn("AA_MMIO Mem[AA_MEM_MAX];", hdr)
        for f in SOURCES + list((WIN / "include").glob("*.h")):
            view = without_speaker_blocks(f.read_text())
            for role in ("AA_MMIO_AMP_I2C", "AA_MMIO_SDZ_GUARD"):
                self.assertNotIn(role, view, f.name)
            self.assertNotRegex(view, r"(?<!AA_MMIO )Mem\[\s*(6|7|AA_MEM_COUNT|AA_MEM_MAX)\s*\]", f.name)  # no access
        # Register access goes through the role switch of hw_exec.c, which has no optional role.
        hw = (WIN / "src" / "hw_exec.c").read_text()
        roles = set(re.findall(r"mem = (AA_MMIO_\w+);", hw))
        self.assertTrue(roles and not roles & {"AA_MMIO_AMP_I2C", "AA_MMIO_SDZ_GUARD"}, roles)
        common = (ROOT / "drivers" / "audio" / "common" / "include" / "apple_audio_machine.h").read_text()
        self.assertRegex(common, r"AA_MMIO_COUNT = 6,\s*/\*[^*]*\*/\s*AA_MMIO_AMP_I2C = 6,[^\n]*\n\s*"
                                 r"AA_MMIO_SDZ_GUARD = 7,[^\n]*\n\s*AA_MMIO_MAX = 8")
        self.assertIn("struct aa_mmio_desc mmio[AA_MMIO_MAX];", common)
        # No version bump in this change: the package stays 0.1.12.10.

    def test_crs_variants_against_the_driver_acceptance(self):
        # The generated ACPI variants' memory ranges run through the driver's own acceptance code
        # (common AaMachineMemAccept / AaMachineMemSetOk, the loop of AaEvtPrepareHardware), and the
        # same lists through 0.1.12.10's rule (exactly six, in role order).
        acpi = ROOT / "drivers" / "audio" / "acpi"

        def ranges(name):
            asl = (acpi / name).read_text()
            return [(int(b, 16), int(s, 16)) for b, s in
                    re.findall(r"0x([0-9A-F]{16}), 0x[0-9A-F]{16}, 0x0,\s+0x([0-9A-F]{16})", asl)]

        default, amp, prereq = (ranges(f"J313AppleAudio{v}.asl.inc") for v in ("", "AmpBus", "SpeakerPrereq"))
        self.assertEqual(len(default), 6)
        self.assertEqual(amp, default + [amp[6]])
        self.assertEqual(prereq, amp + [(0x300020000, 0x1000)])
        guard_only = default + [prereq[7]]
        cases = {
            "6": (default, True), "6+amp": (amp, True), "6+guard": (guard_only, True), "6+both": (prereq, True),
            "reordered": (list(reversed(prereq)), True),
            "wrong base": (default[:6] + [(prereq[7][0] + 0x4000, 0x1000)], False),
            "wrong size": (default[:6] + [(prereq[7][0], 0x4000)], False),
            "wrong required": ([(default[0][0] + 0x4000, default[0][1])] + default[1:], False),
            "duplicate": (amp + [amp[6]], False),
            "duplicate required": (default + [default[2]], False),
            "missing required": (default[1:] + [amp[6]], False),
        }
        harness = r"""
#include <stdio.h>
#include <stdlib.h>
#include "apple_audio_machine.h"
int main(int argc, char **argv)
{
    const struct aa_machine *m = AaMachineFind("j313", 4);
    unsigned seen = 0;
    for (int i = 1; i + 1 < argc; i += 2) {
        int role = AaMachineMemAccept(m, seen, strtoull(argv[i], 0, 0), strtoull(argv[i + 1], 0, 0));
        if (role < 0) { puts("REFUSED"); return 0; }
        seen |= 1u << role;
    }
    puts(AaMachineMemSetOk(m, seen) ? "STARTS" : "REFUSED");
    return 0;
}
"""
        import subprocess
        import tempfile
        common = ROOT / "drivers" / "audio" / "common"
        with tempfile.TemporaryDirectory() as d:
            src = Path(d) / "crs.c"
            src.write_text(harness)
            exe = Path(d) / "crs"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", str(common / "include"), str(src),
                            *sorted(str(x) for x in (common / "src").glob("*.c")), "-o", str(exe)], check=True)
            for name, (lst, want) in cases.items():
                args = [str(exe)] + [f"0x{v:x}" for r in lst for v in r]
                got = subprocess.run(args, check=True, capture_output=True, text=True).stdout.strip()
                self.assertEqual(got, "STARTS" if want else "REFUSED", name)
        # 0.1.12.10 (installed): memory descriptor i must equal role i and there must be exactly six.
        machine = default
        old_ok = lambda lst: len(lst) == 6 and lst == machine
        self.assertTrue(old_ok(default))
        for name in ("6+amp", "6+guard", "6+both"):
            self.assertFalse(old_ok(cases[name][0]), name)  # B2 needs a rebuilt driver

    def test_power_down_paths_quiesce(self):
        device = (WIN / "src" / "device.c").read_text()
        d0exit = device.split("NTSTATUS AaEvtD0Exit(", 1)[1]
        # Hardware is always quiesced at D0Exit (model D0_EXIT: mute, DMA, clocks, DART off).
        self.assertIn("AaModelSubmit(ctx, AA_ME_D0_EXIT", d0exit)
        rel = device[device.index("NTSTATUS AaEvtReleaseHardware"):device.index("NTSTATUS AaEvtD0Entry(")]
        self.assertIn("AaModelSubmit(ctx, AA_ME_RELEASE_HW", rel)


class AppleAudioAddPathReceiptTests(unittest.TestCase):
    """H1 EXP2674: Code 31 / 0xC000000D from EvtDeviceAdd left no receipt.  Every status-returning
    creator on the add path is wrapped in AA_ADD_STEP (unique step numbers), the INF resets the
    receipts, and the VERSIONINFO FileVersion equals the INF DriverVer."""

    def test_every_add_path_creator_is_a_step(self):
        drv = (WIN / "src" / "driver.c").read_text()
        cir = (WIN / "src" / "circuit.c").read_text()
        add = drv[drv.index("NTSTATUS AaEvtDeviceAdd("):drv.index("VOID AaAddReceipt(")]
        circ = cir[cir.index("static NTSTATUS AaAddFormats("):cir.index("static NTSTATUS AaEvtCreateStream(")]
        for body in (add, circ):
            # no bare "status = Wdf.../Acx...(" left: each one is an AA_ADD_STEP
            self.assertEqual(re.findall(r"status = (?:Wdf|Acx)\w+\(", body), [])
        steps = re.findall(r"AA_ADD_STEP\((\d+),", add + circ)
        self.assertEqual(len(steps), len(set(steps)))
        for call in ("AcxDeviceInitInitialize", "WdfDeviceCreate", "AcxDeviceInitialize", "WdfInterruptCreate",
                     "WdfTimerCreate", "AcxCircuitCreate", "AcxPinCreate", "AcxJackCreate", "AcxPinAddJacks",
                     "AcxCircuitAddPins", "AcxDataFormatCreate"):
            self.assertRegex(add + circ, r"AA_ADD_STEP\([^;]*" + call + r"\(")
        self.assertIn("AaAddReceipt(999, STATUS_SUCCESS)", add)

    def test_circuits_follow_the_acx_sample(self):
        """ACX AudioCodec sample: component id set, jacks added to the bridge pin, pins added to the
        circuit, circuits added to the device in PrepareHardware and removed in ReleaseHardware."""
        cir = (WIN / "src" / "circuit.c").read_text()
        dev = (WIN / "src" / "device.c").read_text()
        for name in ("AaCreateRenderCircuit", "AaCreateCaptureCircuit"):
            body = cir[cir.index("NTSTATUS " + name + "("):]
            body = body[:body.index("\n}\n")]
            for call in ("AcxCircuitInitSetComponentId(", "AcxPinAddJacks(", "AcxCircuitAddPins(circuit, pins, ARRAYSIZE(pins))"):
                self.assertIn(call, body, name)
            self.assertNotIn("AcxDeviceAddCircuit", body)
        prep = dev[dev.index("NTSTATUS AaEvtPrepareHardware("):dev.index("VOID AaUnmapResources(")]
        rel = dev[dev.index("NTSTATUS AaEvtReleaseHardware("):dev.index("NTSTATUS AaEvtD0Entry(")]
        self.assertEqual(without_speaker_blocks(prep).count("AcxDeviceAddCircuit("), 2)
        self.assertEqual(without_speaker_blocks(rel).count("AcxDeviceRemoveCircuit("), 2)
        # Track B: the speaker circuit joins only in the speaker build, with the model enabled and a channel.
        self.assertEqual(prep.count("AcxDeviceAddCircuit("), 3)
        self.assertEqual(rel.count("AcxDeviceRemoveCircuit("), 3)
        spk = prep[prep.index("AcxDeviceAddCircuit(Device, ctx->SpeakerCircuit)") - 400:]
        self.assertIn("ctx->Spk.model.enabled", spk)
        self.assertIn("ctx->Strm[AA_RT_SPEAKER].HasChannel", spk)

    def test_version_resource_matches_driverver(self):
        inf = (WIN / "AppleAudio.inf").read_text()
        rc = (WIN / "AppleAudio.rc").read_text()
        ver = re.search(r"^DriverVer=[0-9/]+,([0-9.]+)", inf, re.M).group(1)
        self.assertIn(f'VALUE "FileVersion", "{ver}"', rc)
        self.assertIn("FILEVERSION " + ver.replace(".", ","), rc)
        self.assertIn('<ResourceCompile Include="AppleAudio.rc" />', (WIN / "AppleAudio.vcxproj").read_text())
        self.assertIn("HKR,Parameters,AddStep,0x00010001,0", inf)


class AppleAudioAcxAttributesTests(unittest.TestCase):
    """EXP2677/2678: AcxPinCreate(circuit, WDF_NO_OBJECT_ATTRIBUTES, ...) failed with 0xC000000D (AddStep 105).
    Every ACX creator in the pinned WDK ACX 1.1 headers declares Attributes as _In_ (not _In_opt_), so no
    Acx*Create call may receive WDF_NO_OBJECT_ATTRIBUTES or NULL."""

    def test_no_acx_creator_gets_null_attributes(self):
        calls = 0
        for src in (WIN / "src").glob("*.c"):
            text = src.read_text()
            for m in re.finditer(r"\bAcx\w*Create\(([^;]*)\);", text):
                calls += 1
                self.assertNotIn("WDF_NO_OBJECT_ATTRIBUTES", m.group(1), src.name)
                self.assertNotRegex(m.group(1), r",\s*NULL\s*,", src.name)
        self.assertGreaterEqual(calls, 10)


class AppleAudioInfInterfaceTests(unittest.TestCase):
    """W17: ACX ties a circuit to its INF interface by name (AcxCircuitInitAssignName: the CircuitName must match
    the INF string that identifies the audio interface).  Every circuit name has AUDIO + RENDER/CAPTURE + REALTIME
    AddInterface lines with that reference string, as the ACX AudioCodec sample INF does."""

    def test_circuit_names_match_inf_interfaces(self):
        inf = (WIN / "AppleAudio.inf").read_text()
        cir = (WIN / "src" / "circuit.c").read_text()
        names = re.findall(r'DECLARE_CONST_UNICODE_STRING\(name, L"([^"]+)"\)', cir)
        self.assertEqual(sorted(names), ["Headphones", "HeadsetMicrophone", "Speakers"])
        strings = dict(re.findall(r'^(\w[\w.]*)\s*=\s*"([^"]*)"', inf, re.M))
        iface = re.findall(r"^AddInterface=%(\w+)%,%(\w+)%,", inf, re.M)
        by_ref = {}
        for cat, ref in iface:
            by_ref.setdefault(strings[ref], set()).add(cat)
        self.assertEqual(by_ref.get("Headphones"), {"KSCATEGORY_AUDIO", "KSCATEGORY_RENDER", "KSCATEGORY_REALTIME"})
        self.assertEqual(by_ref.get("HeadsetMicrophone"), {"KSCATEGORY_AUDIO", "KSCATEGORY_CAPTURE", "KSCATEGORY_REALTIME"})
        self.assertEqual(by_ref.get("Speakers"), {"KSCATEGORY_AUDIO", "KSCATEGORY_RENDER", "KSCATEGORY_REALTIME"})
        self.assertIn("[AppleAudio_Install.NT.Interfaces]", inf)


class AppleAudioD0ReceiptTests(unittest.TestCase):
    """H1s EXP2686: D0Entry failed (Code 10, KMDF's 0xC000009E) and the receipts could not name the step.
    0.1.12.3 writes D0Step/D0Status before/after every D0Entry step, the controller read-back after AaI2cInit
    and a per-transfer I2C trace; diagnostic only (no branch reads the values)."""

    def test_d0_steps_present(self):
        dev = (WIN / "src" / "device.c").read_text()
        hp = (WIN / "src" / "headphone.c").read_text()
        d0 = dev[dev.index("NTSTATUS AaEvtD0Entry("):dev.index("NTSTATUS AaEvtD0EntryPostInterruptsEnabled(")]
        for step in ("400", "401", "402", "499"):
            self.assertIn("AaD0Receipt(ctx, " + step, d0)
        probe = hp[hp.index("NTSTATUS AaHeadphoneProbe("):hp.index("static NTSTATUS MixerRamp(")]
        for step in ("410", "411", "412", "413", "420", "421", "422", "423"):
            self.assertIn("AaD0Receipt(Ctx, " + step, probe)
        i2c = (WIN / "src" / "i2c.c").read_text()
        self.assertIn("READ_REGISTER_ULONG(I2cReg(Ctx, AA_I2C_REG_REV))", i2c)
        # both transfer kinds go through the shared sequence (apple_audio_i2c.c) and record their trace slot
        self.assertEqual(i2c.count("return Finish(Ctx, t, &info, r);"), 2)
        self.assertIn("AaI2cXferWrite(&b,", i2c)
        self.assertIn("AaI2cXferRead(&b,", i2c)
        # EXP2705: interrupt time is tick-granular; the wait receipt comes from the performance counter
        self.assertIn("KeQueryPerformanceCounter(&freq)", i2c)
        inf = (WIN / "AppleAudio.inf").read_text()
        self.assertIn("HKR,Parameters,D0Step,0x00010001,0", inf)

    def test_diagnostics_do_not_steer(self):
        # The receipt values are written, never read back into a decision.
        for src in (WIN / "src").glob("*.c"):
            text = src.read_text()
            self.assertNotRegex(text, r"if\s*\([^)]*(I2cRegs|I2cTrace|DevId)\b", src.name)


class AppleAudioStreamStartTests(unittest.TestCase):
    """EXP2739: 55 render stream creates, none reached packet allocation (PacketCount 1 refused, HYP)."""

    def test_packet_count_one_or_two(self):
        circ = (WIN / "src" / "circuit.c").read_text()
        alloc = circ[circ.index("static NTSTATUS AaEvtAllocateRtPackets("):]
        alloc = alloc[:alloc.index("\n}\n")]
        self.assertNotIn("PacketCount != AA_RT_PACKETS", alloc)
        self.assertIn("AaRtChunkBytes(PacketCount, PacketSize", alloc)
        ad = (WIN / "src" / "admac.c").read_text()
        self.assertIn("S->AcxPackets == AA_RT_PACKETS)\n            AcxRtStreamNotifyPacketComplete", ad)
        # EXP2742: a single packet's MDL describes exactly the page-rounded packet (AudioCodec sample)
        self.assertIn("mdl = (st->AcxPackets == 1u) ? (ULONG)ROUND_TO_PAGES(st->PacketBytes) : (ULONG)b->Bytes;", circ)
        self.assertIn("WDF_MEMORY_DESCRIPTOR_INIT_MDL(&packets[i].RtPacketBuffer, b->Mdl, mdl);", circ)

    def test_stream_receipt_at_every_callback(self):
        circ = (WIN / "src" / "circuit.c").read_text()
        for step in ("AA_SS_CREATE", "AA_SS_RTCREATE", "AA_SS_ALLOC", "AA_SS_FREE", "AA_SS_PREPARE", "AA_SS_RUN",
                     "AA_SS_PAUSE", "AA_SS_RELEASE", "AA_SS_CLEANUP", "AA_SS_HWLAT"):
            self.assertIn("AaStreamNote(", circ)
            self.assertIn(step, circ, step)
        hp = (WIN / "src" / "headphone.c").read_text()
        for step in ("AA_SS_MCA_ARM", "AA_SS_ADMAC_START", "AA_SS_MCA_RUN", "AA_SS_RAMP"):
            self.assertIn(step, hp, step)
        # never under the stream spin lock (the note may write the registry)
        start = hp[hp.index("static NTSTATUS HwStart("):]
        start = start[:start.index("\n}\n")]
        self.assertLess(start.index("WdfSpinLockRelease(Ctx->StreamLock);"), start.index("AA_SS_ADMAC_START"))
        self.assertIn("JackRcpt.TransitionReads", hp)
        self.assertIn("JackRcpt.PollErrors", hp)

class AppleAudioRegressionSwitchTests(unittest.TestCase):
    """0.1.12.9: ForceJackPlugged (diagnostic, default 0) for unattended stream regression; Rx codec snapshot."""

    def test_force_jack_default_off_and_render_only(self):
        inf = (WIN / "AppleAudio.inf").read_text()
        self.assertIn("HKR,,ForceJackPlugged,0x00010001,0", inf)
        circ = (WIN / "src" / "circuit.c").read_text()
        self.assertIn("*IsConnected = dev->ForceJackPlugged || dev->JackInserted;", circ)
        mic = circ[circ.index("static NTSTATUS AaEvtMicJackPresence("):]
        mic = mic[:mic.index("\n}\n")]
        self.assertNotIn("ForceJackPlugged", mic)  # the mic jack is never forced
        self.assertNotIn("DiagRtCached", inf)

    def test_rx_codec_snapshot(self):
        hp = (WIN / "src" / "headphone.c").read_text()
        self.assertIn("CodecSnap(Ctx, &s->Rcpt, AaCodecSnapRegsRx);", hp)
        for reg in ("CS42L83_ADC_CTL", "CS42L83_ADC_VOLUME", "CS42L83_HS_BIAS_CTL"):
            self.assertIn(reg, hp)

if __name__ == "__main__":
    unittest.main()


class AppleAudioSpeakerStreamTests(unittest.TestCase):
    """Track B (SPEAKER_STAGE3 5b P3 TX part, D9/D11): the speaker render stream exists only in the
    AaSpeakerProtection build; its link is built only for the speaker model's current action; the device
    model's speaker direction is the DMA grant; up = device model first, down = speaker model first; the user
    level is clamped to the build's stage ceiling before it reaches the supervisor."""

    def _src(self, name):
        return (WIN / "src" / name).read_text()

    def test_speaker_stream_is_flag_only(self):
        text = self._src("speaker_stream.c")
        code = re.sub(r"/\*.*?\*/", "", text, flags=re.S).strip()
        self.assertTrue(code.startswith('#include "apple_audio_device.h"\n\n#ifdef AA_SPEAKER_PROTECTION'))
        self.assertTrue(code.endswith("#endif"))
        self.assertEqual(without_speaker_blocks(text).strip(), '#include "apple_audio_device.h"')
        gated = re.search(r"<ItemGroup Condition=\"'\$\(AaSpeakerProtection\)' == 'true'\">(.*?)</ItemGroup>",
                          (WIN / "AppleAudio.vcxproj").read_text(), re.S).group(1)
        for mod in ("src\\speaker_stream.c", "apple_audio_spk_link.c"):
            self.assertIn(mod, gated)

    def test_speaker_stream_teardown_contract(self):
        # F4 (first-sound review): the Windows-side teardown, which has no kernel harness.  Each check kills one of
        # the review's surviving mutants: stop without DataStop; the device model's revoke without stopping running
        # data; the DPC without the SERDES stop; unprepare without the link shutdown; DART unmap leaving PTEs.
        def body(text, sig, end="\n}\n"):
            b = text[text.index(sig):]
            return b[:b.index(end)]

        def case(text, label, end="break;"):
            b = text[text.index(label):]
            return b[:b.index(end)]

        ss = re.sub(r"/\*.*?\*/", "", self._src("speaker_stream.c"), flags=re.S)
        ds = body(ss, "static VOID DataStop(")
        self.assertLess(ds.index("s->Running = FALSE;"), ds.index("AaMcaPlanTxStop(L, &plan)"))
        self.assertIn("(VOID)AaRunPlan(Ctx, &plan);", ds)
        self.assertLess(ds.index("AaMcaPlanTxStop(L, &plan)"), ds.index("AaAdmacStop(Ctx, s);"))
        link = body(ss, "NTSTATUS AaSpeakerLinkAction(")
        stop = case(link, "case AA_SA_FSM_STOP:")
        self.assertIn("DataStop(Ctx, NT_SUCCESS(status) ? &l : NULL);", stop)
        unprep = case(link, "case AA_SA_FSM_UNPREPARE:")
        self.assertIn("!AaMcaPlanTxShutdown(&l, &plan)", unprep)
        self.assertIn("(VOID)AaRunPlan(Ctx, &plan);", unprep)
        self.assertIn("Ctx->SpkLinkValid = FALSE;", unprep)
        dma = body(ss, "NTSTATUS AaSpeakerDmaAction(")
        revoke = case(dma, "case AA_MA_FSM_STOP:", "default:")
        run = revoke[revoke.index("if (running) {"):]
        for needle in ("AaMcaPlanTxStop(&l, &plan)", "(VOID)AaRunPlan(Ctx, &plan);", "AaAdmacStop(Ctx, s);",
                       "InterlockedExchange(&Ctx->SpkDmaFault, 1);", "WdfWorkItemEnqueue(Ctx->FaultWork);"):
            self.assertIn(needle, run)
        self.assertIn("s->Running = FALSE;", revoke[:revoke.index("if (running) {")])
        dpc = body(ss, "VOID AaSpeakerDpcStop(")
        self.assertIn("AaMcaPlanTxStop(&Ctx->SpkLink, &plan)", dpc)
        self.assertIn("(VOID)AaRunPlan(Ctx, &plan);", dpc)
        self.assertIn("InterlockedExchange(&Ctx->SpkDmaFault, 1);", dpc)
        ad = re.sub(r"/\*.*?\*/", "", self._src("admac.c"), flags=re.S)
        fault = body(ad, "static BOOLEAN AdFault(")
        spk = fault[fault.index("if (S->Dir == AA_RT_SPEAKER) {"):]
        spk = spk[:spk.index("}")]
        self.assertLess(spk.index("AaSpeakerDpcStop(Ctx);"), spk.index("AaAdmacStop(Ctx, S);"))
        dart = re.sub(r"/\*.*?\*/", "", self._src("dart.c"), flags=re.S)
        unmap = body(dart, "VOID AaDmaUnmap(")
        loop = re.search(r"for \(off = 0; off < Buffer->Bytes; off \+= AA_DART_PAGE\)\s*"
                         r"Ctx->Dart\.L2\[AaDartL2Index\(Buffer->Iova \+ off\)\] = 0;", unmap)
        self.assertIsNotNone(loop)
        self.assertLess(unmap.index("KeMemoryBarrier();"), unmap.index("AaDartPlanInvalidate("))
        self.assertIn("Buffer->Mapped = FALSE;", unmap)

    def test_speaker_tx_run_under_the_stream_lock(self):
        # First-sound review F5: the device model's revoke (StreamLock) could run between the channel start and the
        # TX run and stop the channel, then TX run set the SERDES enable again.  The TX run now happens inside the
        # same StreamLock section as the channel start, only when the start left the stream Running.
        ss = re.sub(r"/\*.*?\*/", "", self._src("speaker_stream.c"), flags=re.S)
        start = ss[ss.index("case AA_SA_FSM_START:"):ss.index("case AA_SA_FSM_STOP:")]
        locked = start[start.index("WdfSpinLockAcquire(Ctx->StreamLock);"):start.index("WdfSpinLockRelease(Ctx->StreamLock);")]
        self.assertIn("AaMcaPlanTxRun(&l, &plan)", locked)
        self.assertLess(locked.index("status = AaAdmacStart(Ctx, s);"), locked.index("AaMcaPlanTxRun(&l, &plan)"))
        self.assertEqual(start.count("AaMcaPlanTxRun("), 1)

    def test_speaker_volume_range_and_circuit_receipt(self):
        # First-sound review F6: the element's Minimum is exactly -96 dB in KS units (not -9600 x 655 = -95.95 dB),
        # Maximum is the stage ceiling, at least one 0.5 dB step above Minimum in every build (the floor build had
        # Max -96 dB < Min -95.95 dB, which AcxVolumeCreate may refuse), and the range is whole steps.  The speaker
        # circuit's last DeviceAdd step and status get their own receipt (AddStep is overwritten by 999/300/301).
        ss = re.sub(r"/\*.*?\*/", "", self._src("speaker_stream.c"), flags=re.S)
        self.assertIn("#define AA_SPK_VOL_MIN_LEVEL (-96L * AA_KS_DB)", ss)
        self.assertIn("vcfg.Minimum = AA_SPK_VOL_MIN_LEVEL;", ss)
        self.assertIn("vcfg.Maximum = MaxLevel();", ss)
        ks, step, mn = 65536, 32768, -96 * 65536
        for ceiling_cdb in (-10000, -3000):  # floor build, S build
            top = (ceiling_cdb * ks) // 100 if (ceiling_cdb * ks) % 100 == 0 else -((-ceiling_cdb * ks) // 100)
            top = max(top, mn + step)
            self.assertGreater(top, mn)
            self.assertEqual((top - mn) % step, 0, ceiling_cdb)
        ml = ss[ss.index("static LONG MaxLevel(VOID)\n{"):]
        ml = ml[:ml.index("\n}\n")]
        self.assertIn("AA_SPK_VOL_MIN_LEVEL + AA_SPK_VOL_STEP", ml)
        drv = re.sub(r"/\*.*?\*/", "", self._src("driver.c"), flags=re.S)
        self.assertIn('L"SpkCircuitRcpt"', drv)
        add = drv[drv.index("AaCreateSpeakerCircuit(device, ctx)"):]
        self.assertIn("AaSpeakerCircuitReceipt(", add[:400])

    def test_speaker_link_only_for_the_models_action(self):
        # The one place that builds the speaker link: SpkLink(), from AaSpkNext of the model under SpkLock.
        calls = [s.name for s in SOURCES if "AaMachineSpeakerLink(" in s.read_text()]
        self.assertEqual(calls, ["speaker_stream.c"])
        text = self._src("speaker_stream.c")
        self.assertEqual(text.count("AaMachineSpeakerLink("), 1)
        fn = text[text.index("static NTSTATUS SpkLink("):text.index("static NTSTATUS RunBuilt(")]
        self.assertIn("AaSpkNext(&Ctx->Spk.model)", fn)
        self.assertIn("if (a.kind != Kind)", fn)
        # speaker.c's link executor is the hook into it, nothing else.
        glue = SPEAKER_GLUE.read_text()
        link = glue[glue.index("static NTSTATUS LinkAction("):glue.index("/* Executes one model action")]
        self.assertIn("return AaSpeakerLinkAction(Ctx, Kind);", link)
        # Clocks before any SDZ release: FSM_PREPARE runs TxConfigure then ClocksOn.
        prep = text[text.index("case AA_SA_FSM_PREPARE:"):text.index("case AA_SA_FSM_START:")]
        self.assertLess(prep.index("AaMcaPlanTxConfigure"), prep.index("AaMcaPlanClocksOn"))
        # START only over granted packets (StreamLock).
        start = text[text.index("case AA_SA_FSM_START:"):text.index("case AA_SA_FSM_STOP:")]
        locked = start[start.index("WdfSpinLockAcquire"):start.index("WdfSpinLockRelease")]
        self.assertIn("!Ctx->SpkDmaGranted", locked)
        self.assertIn("AaAdmacStart(Ctx, s)", locked)

    def test_device_model_speaker_direction_is_the_grant(self):
        hp = self._src("headphone.c")
        ex = hp[hp.index("static NTSTATUS Execute"):hp.index("/* LinkLock held: executes the model")]
        guard = ex[ex.index("if (dir >= AA_RT_HP_DIRS"):ex.index("switch (A.kind)")]
        self.assertIn("AaSpeakerDmaAction(Ctx, A.kind)", guard)
        self.assertIn("STATUS_NOT_SUPPORTED", without_speaker_blocks(guard))  # default build: never a link
        ad = self._src("admac.c")
        self.assertIn("AaRtAdmacCarveoutBlock(S->Dir)", ad)
        ack = ad[ad.index("static BOOLEAN AdAck("):ad.index("static ULONG AdUs(")]
        self.assertLess(ack.index("if (!S->HasChannel)"), ack.index("READ_REGISTER_ULONG"))

    def test_stream_event_order(self):
        cir = self._src("circuit.c")
        def body(name):
            b = cir[cir.index("static NTSTATUS " + name + "("):]
            return b[:b.index("\n}\n")]
        for up in ("AaEvtStreamPrepareHardware", "AaEvtStreamRun"):
            b = body(up)
            self.assertLess(b.index("AaModelSubmit("), b.index("AaSpeakerStreamEvent("), up)
        for down in ("AaEvtStreamReleaseHardware", "AaEvtStreamPause"):
            b = body(down)
            self.assertLess(b.index("AaSpeakerStreamEvent("), b.index("AaModelSubmit("), down)
        dev = self._src("device.c")
        post = dev[dev.index("NTSTATUS AaEvtD0EntryPostInterruptsEnabled"):dev.index("NTSTATUS AaEvtD0ExitPreInterruptsDisabled")]
        self.assertLess(post.index("AA_ME_POST_IRQ"), post.index("AA_SE_POST_IRQ"))

    def test_user_volume_clamped_to_the_stage_ceiling(self):
        text = self._src("speaker_stream.c")
        fn = text[text.index("static VOID SpkApplyVolume("):text.index("static EVT_ACX_VOLUME_ASSIGN_LEVEL")]
        self.assertIn("req > AA_SPK_STAGE_CEILING_CDB ? AA_SPK_STAGE_CEILING_CDB : req", fn)
        self.assertLess(fn.index("AA_SPK_STAGE_CEILING_CDB"), fn.index("SsSetUserVolume("))
        self.assertLess(fn.index("SsSetUserVolume("), fn.index("AaSpeakerEvent(Ctx, AA_SE_USER_VOLUME)"))
        self.assertIn("applied = SS_LOCK_CDB;", fn)  # mute = the lock level
        self.assertEqual(text.count("SsSetUserVolume("), 1)
        self.assertIn("vcfg.Maximum = MaxLevel();", text)


class AppleAudioReceiptsExp2770Tests(unittest.TestCase):
    """Receipts package after EXP2770 (FIRST_SOUND_EXP2770_ANALYSIS.md section 5, sheet S-RCPT): the decoder's
    expected-value tables are pinned to the C plans (addresses from the layout, values from the plans as executed),
    and the capture code only reads."""

    COMMON = ROOT / "drivers" / "audio" / "common"
    LINK_ROW = re.compile(r"@\((\d+), '([^']+)', (0x[0-9a-f]+)L, '(\w+)', '(\w+)', (0x[0-9a-f]+)L, (0x[0-9a-f]+)L, '([^']*)'\)")
    AMP_ROW = re.compile(r"@\((0x[0-9a-f]+), '([^']+)', '(\w+)', (0x[0-9a-f]+)L, (0x[0-9a-f]+)L, (0x[0-9a-f]+)L, '([^']*)'\)")

    def _dump(self):
        import subprocess
        import tempfile
        srcs = sorted(str(p) for p in (self.COMMON / "src").glob("*.c"))
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "rtd"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(self.COMMON / "include"),
                            str(self.COMMON / "tests" / "rcpt_table_dump.c"), *srcs, "-lm", "-o", str(exe)],
                           check=True, cwd=ROOT)
            return subprocess.run([str(exe)], check=True, text=True, capture_output=True).stdout

    def _tables(self):
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        link = ps[ps.index("# BEGIN S-RCPT LINK TABLE"):ps.index("# END S-RCPT LINK TABLE")]
        amp = ps[ps.index("# BEGIN S-RCPT AMP TABLE"):ps.index("# END S-RCPT AMP TABLE")]
        iova = int(re.search(r"(?m)^\$SpkIova = (0x[0-9a-f]+)L$", link).group(1), 16)  # the one address the script knows
        link = re.sub(r"\(\$SpkIova \+ (0x[0-9a-f]+)\),", lambda m: hex(iova + int(m.group(1), 16)) + "L,", link)
        link = link.replace("$SpkIova,", hex(iova) + "L,")
        return self.LINK_ROW.findall(link), self.AMP_ROW.findall(amp)

    def test_tables_pinned_to_the_c_plans(self):
        out = self._dump()
        lrows, arows = self._tables()
        layout = {int(m[0]): (int(m[1], 16), int(m[2], 16), int(m[3], 16))
                  for m in re.findall(r"^L (\d+) ([0-9a-f]+) ([0-9a-f]+) ([0-9a-f]+)$", out, re.M)}
        self.assertEqual(len(layout), 61)
        self.assertEqual([int(r[0]) for r in lrows], list(range(61)))
        for rid, name, addr, rule, when, mask, value, note in lrows:
            caddr, wr, wm = layout[int(rid)]
            self.assertEqual(int(addr, 16), caddr, name)
            self.assertIn(rule, ("EQ", "MASK", "GE", "REC", "PTE", "PTEHI", "DESC", "DLEN"), name)
            self.assertIn(when, ("ANY", "LINK", "RUN"), name)
            if rule in ("EQ", "MASK") and wm and not note.startswith("W1C"):
                rm = 0xffffffff if rule == "EQ" else int(mask, 16)
                cm = rm & wm
                self.assertEqual(wr & cm, int(value, 16) & cm, name + ": the table disagrees with the executed plan")
        # every register the executed plans write on this link has a checking row (not REC)
        for rid, (caddr, wr, wm) in layout.items():
            if wm and rid not in (37,):  # 37: write-1-to-clear, checked on its ERR bit
                self.assertNotEqual(lrows[rid][3], "REC", lrows[rid][1])
        reads = [int(x, 16) for x in re.findall(r"^R ([0-9a-f]+)$", out, re.M)]
        self.assertEqual([int(r[0], 16) for r in arows], sorted(reads))
        self.assertEqual(sorted(reads), sorted(set(reads)))
        writes = {}
        for a, reg, val in re.findall(r"^A (\d) ([0-9a-f]+) ([0-9a-f]+)$", out, re.M):
            writes[(int(a), int(reg, 16))] = int(val, 16)
        for reg, name, rule, mask, left, right, note in arows:
            reg = int(reg, 16)
            for amp, want in ((0, int(left, 16)), (1, int(right, 16))):
                if rule in ("EQ", "MASK") and (amp, reg) in writes:
                    self.assertEqual(writes[(amp, reg)] & int(mask, 16), want, f"amp{amp} {name}")
            if rule in ("EQ", "MASK"):
                self.assertTrue(any(k[1] == reg for k in writes) or name in ("PAGE", "BOOK"), name)
        sizes = re.search(r"^S (\d+) (\d+) (\d+)$", out, re.M).groups()
        self.assertEqual(tuple(int(x) for x in sizes), (1016, 476, 288))  # SpkPcmRcpt v2 (EXP2774 window analysis)

    def test_linux_differences_named(self):
        # the analysis' only register differences against Linux are printed next to the values
        _, arows = self._tables()
        notes = {r[1]: r[6] for r in arows}
        self.assertIn("RX_SCFG 00", notes["TDM_CFG2"])
        self.assertIn("Linux 0x0a", notes["TDM_CFG2"])

    def test_capture_code_only_reads(self):
        text = (WIN / "src" / "speaker_stream.c").read_text()
        rc = text[text.index("/* ------------------------------------------------------- receipts (after EXP2770)"):]
        self.assertNotIn("WRITE_REGISTER", rc)
        self.assertNotIn("AaRunPlan", rc)
        self.assertIn("READ_REGISTER_ULONG", rc)
        # MMIO only through a role mapping, bounds checked; page entries only under the grant
        self.assertIn("(SIZE_T)src->offset + 4u > mm->Length", rc)
        self.assertIn("if (Ctx->SpkDmaGranted && Ctx->Dart.L2)", rc)
        tick = rc[rc.index("VOID AaSpeakerRcptTick("):rc.index("VOID AaSpeakerPcmChunk(")]
        for cond in ("Ctx->Spk.model.res", "Ctx->Spk.model.hw_ok", "Ctx->Spk.model.fsm.hw != AA_HW_OFF",
                     "AA_PWR_DX", "WdfWaitLockAcquire(Ctx->SpkLock"):
            self.assertIn(cond, tick)
        # the hooks elsewhere are flag-guarded and call only the receipt functions
        hw = (WIN / "src" / "hw_exec.c").read_text()
        self.assertIn("#ifdef AA_SPEAKER_PROTECTION\n    AaSpeakerRcptEcho(Ctx, Plan);", hw)
        for f in ("admac.c", "dart.c", "headphone.c", "hw_exec.c"):
            body = (WIN / "src" / f).read_text()
            self.assertNotRegex(without_speaker_blocks(body), r"AaSpeakerRcpt|AaSpeakerPcm|SpkRcpt", f)

    def test_sheet_lists_the_decoder_table(self):
        # S-RCPT: the sheet's expected values are the decoder's (same entries, addresses and amp registers), the
        # build is the floor-stage speaker build, the switch is set, and stop and rollback are written down.
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        sec = sheet[sheet.index("## S-RCPT: silent receipts run"):sheet.index("## S2:")]
        lrows, arows = self._tables()
        for rid, name, addr, *_ in lrows:
            self.assertIn(f"| {rid} | {name} | 0x{int(addr, 16):08x} |", sec)
        for reg, name, *_ in arows:
            self.assertIn(f"| 0x{int(reg, 16):02x} | {name} |", sec)
        for word in ("/p:AaSpeakerProtection=true /p:AaSpkStage=S", "`SpeakerProtection` = 1", "lowest non-muted step",
                     "Exclusive mode", "48000 Hz, 32-bit container, 24 valid", "S-RCPT VERDICT: PASS",
                     "**Stop", "**Rollback:**", "byte-identical to 36077e4c5", "**correction:**", "CURRENT"):
            self.assertIn(word, sec)

    def test_sense_capture_glue(self):
        # Sense stage 1 (SENSE_CAPTURE_STAGE0.md section 0, architect GO conditions 2 and 4): the capture is flag-only
        # and diagnostic (the protection model never gets a sense block), SENSE_START proves ps_mca2 on through the
        # guard FACTS before the first cluster-2 access, the device model owns the chunk buffers with the speaker
        # packets, UNMAP stops a running capture, the shared ISR/DPC serve channel 11, SpkSenseRcpt is decoded.
        def body(text, sig, end="\n}\n"):
            b = text[text.index(sig):]
            return b[:b.index(end)]

        def case(text, label, end="break;"):
            b = text[text.index(label):]
            return b[:b.index(end)]

        nc = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        sense = _src("speaker_sense.c")
        code = nc(sense).strip()
        self.assertTrue(code.startswith('#include "apple_audio_device.h"\n\n#ifdef AA_SPEAKER_PROTECTION'))
        self.assertTrue(code.endswith("#endif"))
        gated = re.search(r"<ItemGroup Condition=\"'\$\(AaSpeakerProtection\)' == 'true'\">(.*?)</ItemGroup>",
                          (WIN / "AppleAudio.vcxproj").read_text(), re.S).group(1)
        for mod in ("src\\speaker_sense.c", "apple_audio_spk_sense.c"):
            self.assertIn(mod, gated)
        # the default build is diagnostic only: no sense block reaches the protection model outside the evidence switch
        ev = re.compile(r"#ifdef AA_SPK_SENSE_EVIDENCE\n.*?#endif[^\n]*\n", re.S)
        for src in SOURCES:
            for word in ("SsSenseBlock(", "SsSenseFeed(", "AA_SE_SENSE_FRESH"):
                self.assertNotIn(word, nc(ev.sub("", src.read_text())), src.name)
        # SENSE_START: the model's own link, then the start; SENSE_STOP: the stop (no NOT_SUPPORTED any more)
        ss = nc(_src("speaker_stream.c"))
        link = body(ss, "NTSTATUS AaSpeakerLinkAction(")
        st = case(link, "case AA_SA_SENSE_START:")
        self.assertNotIn("STATUS_NOT_SUPPORTED", st)
        self.assertLess(st.index("AaMachineSenseLink(Ctx->Machine, AA_SPK_RATE, &Ctx->Spk.model"), st.index("AaSenseStart(Ctx, &"))
        self.assertIn("AaSenseStop(Ctx);", case(link, "case AA_SA_SENSE_STOP:"))
        # the power proof precedes every cluster-2 access, and refuses without platform ok
        s = nc(sense)
        start = body(s, "NTSTATUS AaSenseStart(")
        gate = start.index("facts = AaSpeakerGuardFacts(Ctx);")
        for later in ("SenseReadBack(Ctx, L, AA_SNR_PT_BEFORE)", "AaMcaPlanSenseConfigure(L, &plan)",
                      "AaMcaPlanSenseClocksOn(L, &plan)", "AaMcaPlanRxArm(L, &plan)"):
            self.assertLess(gate, start.index(later), later)
        self.assertIn("if (facts == SDZP_DROPPED || !(facts & SDZP_FACT_PLATFORM)) {", start)
        self.assertIn("Ctx->SenseRcpt.facts = facts;", start)
        spk = nc(_src("speaker.c"))
        gf = body(spk, "ULONG AaSpeakerGuardFacts(")
        self.assertLess(gf.index("PageRead(Ctx, SDZP_REG_ID) != SDZP_ID_VALUE"), gf.index("PageRead(Ctx, SDZP_REG_FACTS)"))
        # the mapped check and the channel start in one StreamLock section
        sec = start[start.index("WdfSpinLockAcquire(Ctx->StreamLock);\n        Ctx->SenseLink = *L;"):]
        sec = sec[:sec.index("WdfSpinLockRelease(Ctx->StreamLock);")]
        for word in ("if (!Ctx->SenseMapped) {", "AaAdmacPlanChannelSetup(ch, AA_SENSE_SAMPLE_BYTES, AA_SENSE_CHANNELS,",
                     "AaRtAdmacCarveoutBlock(AA_RT_SENSE)", "AaAdmacPlanStart(ch, SnIrq(Ctx), &plan)",
                     "AaMcaPlanRxRun(L, &plan)", "SenseStopLocked(Ctx);"):
            self.assertIn(word, sec)
        self.assertLess(sec.index("if (!Ctx->SenseMapped) {"), sec.index("AaAdmacPlanChannelSetup("))
        self.assertLess(sec.index("AaAdmacPlanStart("), sec.index("AaMcaPlanRxRun("))
        # stop: RXB off before the channel, the consumer SYNCGEN off after
        stop = body(s, "static VOID SenseStopLocked(")
        self.assertLess(stop.index("Ctx->SenseRunning = FALSE;"), stop.index("AaMcaPlanRxStop(&Ctx->SenseLink, &plan)"))
        self.assertLess(stop.index("AaMcaPlanRxStop("), stop.index("AaAdmacPlanStop(ch, &plan)"))
        sstop = body(s, "VOID AaSenseStop(")
        self.assertLess(sstop.index("SenseStopLocked(Ctx);"), sstop.index("AaMcaPlanSenseClocksOff(&l, &plan)"))
        # the device model owns the buffers (speaker direction); UNMAP stops a running capture before the PTEs go
        un = body(s, "VOID AaSenseUnmap(")
        self.assertLess(un.index("SenseStopLocked(Ctx);"), un.index("AaDmaUnmap(Ctx, &Ctx->SenseBuf[i], Invalidate);"))
        hp = nc(_src("headphone.c"))
        ex = body(hp, "static NTSTATUS Execute(")
        for word in ("AaSenseAllocate(Ctx);", "AaSenseFree(Ctx);", "AaSenseMap(Ctx);", "AaSenseUnmap(Ctx, mmio);"):
            self.assertIn(word, ex)
            self.assertIn("dir == AA_RT_SPEAKER", ex[max(0, ex.index(word) - 160):ex.index(word)], word)
        self.assertIn("AaSenseDartFreed(Ctx);", body(nc(_src("dart.c")), "VOID AaDartFreeTables("))
        # one interrupt line: the ISR acknowledges channel 11, the DPC drains it under StreamLock
        ad = nc(_src("admac.c"))
        self.assertIn("mine |= AaSenseIsrAck(ctx);", body(ad, "BOOLEAN AaAdmacIsr("))
        dpc = body(ad, "VOID AaAdmacDpc(")
        self.assertLess(dpc.index("WdfSpinLockAcquire(ctx->StreamLock);"), dpc.index("AaSenseDpc(ctx);"))
        self.assertLess(dpc.index("AaSenseDpc(ctx);"), dpc.index("WdfSpinLockRelease(ctx->StreamLock);"))
        # the receipt, its size and its decoder with the pass lines stated before the run
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        self.assertIn("struct aa_snr SenseRcpt;", hdr)
        self.assertIn('L"SpkSenseRcpt"', sense)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("SpkSenseRcpt", "1020", "THD+N", "facts", "PLATFORM", "rate", "rails", "'SpkSenseRcpt'", "readOk"):
            self.assertIn(word, ps)
        # 1a prints the 1b level (stage-0 note section 3): V noise floor + 40 dB, up to the next 0.5 dB step, capped at
        # -40 dB; a floor above 10 LSB rms stops instead of raising the level
        for word in ("1b level (V noise floor + 40 dB, next 0.5 dB step, capped at -40 dB)", "[math]::Min(-40.0",
                     "[math]::Ceiling(", "floor above 10 LSB rms: stop and report"):
            self.assertIn(word, ps)

    def test_sense_chunks_tagged_with_the_amp_state(self):
        # v2 (after EXP2780: the right amp's amps-off chunks carried transients): the speaker model's drain publishes
        # the amp state (ACTIVE with SDZ held) to the DPC; a chunk is ACTIVE only when the state was ACTIVE at its
        # completion and at the previous completion with no change in between (no straddle of a transition or of a
        # volume write); the teardown actions clear the state before they execute.
        nc = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        spk = nc(_src("speaker.c"))
        dl = spk[spk.index("static VOID DrainLocked("):]
        dl = dl[:dl.index("\n}\n")]
        pre = dl.index("AaSenseAmpBefore(Ctx, a);")
        self.assertLess(pre, dl.index("SsActionDone("))
        self.assertLess(dl.index("SsActionDone("), dl.index("AaSenseAmpAfter(Ctx, a);"))
        sense = nc(_src("speaker_sense.c"))
        before = sense[sense.index("VOID AaSenseAmpBefore("):]
        before = before[:before.index("\n}\n")]
        for kind in ("AA_SA_AMP_SHUTDOWN", "AA_SA_SDZ_LOW", "AA_SA_FSM_STOP", "AA_SA_FSM_UNPREPARE", "AA_SA_SENSE_STOP",
                     "AA_SA_AMP_DVC"):
            self.assertIn(kind, before)
        after = sense[sense.index("VOID AaSenseAmpAfter("):]
        after = after[:after.index("\n}\n")]
        self.assertIn("Ctx->Spk.model.amp == AA_AMP_ACTIVE && Ctx->Spk.model.sdz", after)
        dpc = sense[sense.index("VOID AaSenseDpc("):]
        dpc = dpc[:dpc.index("\n}\n")]
        self.assertIn("tag = act && Ctx->SensePrevActive && ep == Ctx->SensePrevEpoch;", dpc)
        self.assertLess(dpc.index("tag = act"), dpc.index("AaSnrChunk(&Ctx->SenseRcpt,"))
        self.assertIn("AA_SENSE_CHUNK_FRAMES, tag ? 1 : 0);", dpc)
        start = sense[sense.index("NTSTATUS AaSenseStart("):]
        self.assertIn("Ctx->SensePrevActive = FALSE;", start[:start.index("\n}\n")])
        prep = sense[sense.index("VOID AaSensePrepare("):]
        prep = prep[:prep.index("\n}\n")]
        self.assertIn("AaSnrSetVoltageChannels(&Ctx->SenseRcpt, p->spk[0].vs_chan, p->spk[1].vs_chan);", prep)
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        for f in ("volatile LONG SenseAmpActive;", "volatile LONG SenseAmpEpoch;", "BOOLEAN SensePrevActive;",
                  "LONG SensePrevEpoch;"):
            self.assertIn(f, hdr)

    def test_protection_shadow_glue(self):
        # The shadow has its own context, runs in the sense DPC after the analysis, and nothing it computes leaves the
        # receipt: no source but the receipt code reads SenseShadow, no protection input is called from the glue.
        nc = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        sense = nc(_src("speaker_sense.c"))
        dpc = sense[sense.index("VOID AaSenseDpc("):]
        dpc = dpc[:dpc.index("\n}\n")]
        self.assertLess(dpc.index("AaSnrChunk(&Ctx->SenseRcpt,"), dpc.index("AaShdChunk(&Ctx->SenseShadow, &Ctx->ShadowRcpt,"))
        start = sense[sense.index("NTSTATUS AaSenseStart("):]
        self.assertIn("AaShdStart(&Ctx->SenseShadow, &Ctx->ShadowRcpt, Ctx->Machine->protection,",
                      start[:start.index("\n}\n")])
        for src in SOURCES:
            text = nc(src.read_text())
            if src.name != "speaker_sense.c":
                self.assertNotIn("SenseShadow", text, src.name)
                self.assertNotIn("ShadowRcpt", text, src.name)
            for call in ("SpProcessBlock(", "SpSense("):
                self.assertNotIn(call, text, src.name)
        self.assertIn('L"SpkShadowRcpt"', _src("speaker_sense.c"))
        gated = re.search(r"<ItemGroup Condition=\"'\$\(AaSpeakerProtection\)' == 'true'\">(.*?)</ItemGroup>",
                          (WIN / "AppleAudio.vcxproj").read_text(), re.S).group(1)
        self.assertIn("apple_audio_spk_shadow.c", gated)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("'SpkShadowRcpt'", "S-SHADOW VERDICT", "never drives the volume", "coil", "magnet"):
            self.assertIn(word, ps)

    def test_sense_evidence_glue(self):
        # Sense connected to the protection model only with /p:AaSpkSense=evidence (default off: 0.1.12.21's behaviour).
        # The DPC copies the block and its time into the queue, the worker judges and feeds it under SpkLock.
        nc = lambda t: re.sub(r"/\*.*?\*/", "", t, flags=re.S)
        proj = (WIN / "AppleAudio.vcxproj").read_text()
        self.assertIn("<AaSpkSense Condition=\"'$(AaSpkSense)' == ''\">diagnostic</AaSpkSense>", proj)
        self.assertRegex(proj, r"'\$\(AaSpeakerProtection\)' == 'true' And '\$\(AaSpkSense\)' == 'evidence'\">AA_SPK_SENSE_EVIDENCE=1;")
        self.assertEqual(proj.count("AA_SPK_SENSE_EVIDENCE=1"), 1)
        ev = re.compile(r"#ifdef AA_SPK_SENSE_EVIDENCE\n.*?#endif[^\n]*\n", re.S)
        for src in SOURCES:
            text = nc(ev.sub("", src.read_text()))
            for word in ("AaFeed", "SsSenseFeed(", "SenseWork", "SsSenseBlock("):
                self.assertNotIn(word, text, src.name)
        sense, spk, stream = _src("speaker_sense.c"), nc(_src("speaker.c")), nc(_src("speaker_stream.c"))
        dpc = sense[sense.index("VOID AaSenseDpc("):]
        dpc = nc(dpc[:dpc.index("\n}\n")])
        self.assertLess(dpc.index("AaFeedPut(&Ctx->SenseFeed,"), dpc.index("(VOID)SensePush(Ctx, buf);"))
        self.assertIn("WdfWorkItemEnqueue(Ctx->SenseWork);", dpc)
        work = spk[spk.index("VOID AaSenseWork("):]
        work = work[:work.index("\n}\n")]
        self.assertLess(work.index("WdfWaitLockAcquire(ctx->SpkLock"), work.index("SsSenseFeed(&ctx->Spk, b,"))
        self.assertLess(work.index("SsSenseFeed("), work.index("AaFeedPop(&ctx->SenseFeed)"))
        self.assertIn("AaFeedTx(&Ctx->SenseFeed,", stream)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        self.assertIn("$fd = $p.SpkFeedRcpt", ps)
        gated = re.findall(r"<ItemGroup Condition=\"([^\"]+)\">\s*<ClCompile Include=\"[^\"]*apple_audio_spk_feed.c\"", proj)
        self.assertEqual(gated, ["'$(AaSpeakerProtection)' == 'true' And '$(AaSpkSense)' == 'evidence'"])
        dev = nc(_src("device.c"))
        for fn in ("NTSTATUS AaEvtReleaseHardware(", "NTSTATUS AaEvtD0Exit("):
            body = dev[dev.index(fn):]
            self.assertIn("AaSenseWorkFlush(ctx);", body[:body.index("\n}\n")], fn)

    def test_sense_decoder_v2_pass_lines(self):
        # v2 (architect order after EXP2780): ACTIVE-chunk lines judged, all-chunk values printed beside them; THD from
        # harmonics 2..10 judged (1a' > 30 % = distorted, stop; 1b < 1 % clean, > 5 % distorted, between = repeat
        # once); the broadband residual recorded, not judged; v2 layout offsets from the C struct.
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("SpkSenseRcpt v", "1288", "THD(harmonics)", "> 30 %", "< 1 % clean", "> 5 % distorted",
                     "repeat once", "ACTIVE chunks", "all chunks (not judged)", "broadband THD+N (recorded, not judged)",
                     "1020", "1028", "1092", "1108", "1112", "1144"):
            self.assertIn(word, ps)
        # synthetic 1a' on the builder (2026-11-19): a distorted LEFT channel (index 0) read "not distorted" because
        # PowerShell takes a filtered list holding 0 as false - the stop line counts
        one = ps[ps.index("if ($SenseStep -eq '1a1') {"):]
        one = one[:one.index("\n    }\n")]
        self.assertIn("$bad = @(@(0, 1) | Where-Object {", one)
        self.assertIn("if ($bad -gt 0) { 'DISTORTED - STOP' }", one)
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        sec = sheet[sheet.index("## S-SENSE v2"):]
        sec = sec[:sec.index("\n## ", 5)]
        for word in ("0.1.12.20", "THD(harmonics) > 30 %", "THD(harmonics) < 1 %", "> 5 %", "repeat once",
                     "1a again", "ACTIVE", "capped at -40 dB", "EXP2780"):
            self.assertIn(word, sec)

    def test_speakers_start_at_the_floor(self):
        # 0.1.12.27: a stream opened before anyone set a volume played at the stage ceiling (-30 dB).
        nc = re.sub(r"/\*.*?\*/", "", _src("speaker_stream.c"), flags=re.S)
        prep = nc[nc.index("VOID AaSpeakerStreamPrepare("):]
        prep = prep[:prep.index("\n}\n")]
        self.assertIn("Ctx->SpkLevel[i] = AA_SPK_VOL_MIN_LEVEL;", prep)
        self.assertNotIn("MaxLevel()", prep)
        self.assertLess(nc.index("#define AA_SPK_VOL_MIN_LEVEL"), nc.index("VOID AaSpeakerStreamPrepare("))

    def test_ring_sum_glue(self):
        # SpkRingRcpt: every chunk of a capture moves the place in the ring, ACTIVE ones are summed; the ring length
        # comes from the stream; written at the start and stop of a capture, not once a second (51 KB).
        nc = re.sub(r"/\*.*?\*/", "", _src("speaker_sense.c"), flags=re.S)
        start = nc[nc.index("NTSTATUS AaSenseStart("):]
        start = start[:start.index("\n}\n")]
        self.assertIn("AaRingReset(&Ctx->SenseRing, AA_RT_RING_PACKETS * Ctx->Strm[AA_RT_SPEAKER].ChunkBytes / AA_FRAME_BYTES,",
                      start)
        self.assertLess(start.index("AaRingReset("), start.index("AaAdmacPlanStart("))
        self.assertIn("SenseRingPublish(Ctx);", start)
        stop = nc[nc.index("VOID AaSenseStop("):]
        stop = stop[:stop.index("\n}\n")]
        self.assertLess(stop.index("SenseStopLocked(Ctx);"), stop.index("SenseRingPublish(Ctx);"))
        dpc = nc[nc.index("VOID AaSenseDpc("):]
        dpc = dpc[:dpc.index("\n}\n")]
        self.assertLess(dpc.index("AaSnrChunk(&Ctx->SenseRcpt,"), dpc.index("AaRingChunk(&Ctx->SenseRing,"))
        self.assertLess(dpc.index("AaRingChunk(&Ctx->SenseRing,"), dpc.index("SensePush(Ctx, buf);"))
        pub = nc[nc.index("VOID AaSenseRcptPublish("):]
        self.assertNotIn("Ring", pub[:pub.index("\n}\n")])
        self.assertEqual(nc.count("SenseRingPublish("), 3)

    def test_dma_address_receipt(self):
        # SpkDmaRcpt: at every stream start the address the DMA reaches (the descriptor words really pushed, walked
        # through the DART's TTBR and tables) beside the CPU's physical address of the same byte.  Reads only.
        text = _src("speaker_stream.c")
        nc = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        act = nc[nc.index("    case AA_SA_FSM_START:"):nc.index("    case AA_SA_FSM_STOP:")]
        self.assertLess(act.index("AaAdmacStart(Ctx, s)"), act.index("SpkDmaCapture(Ctx);"))
        cap = nc[nc.index("static VOID SpkDmaCapture(PAA_DEVICE_CONTEXT Ctx)\n{"):]
        cap = cap[:cap.index("\n}\n")]
        for word in ("AaDartWalk(", "MmGetPhysicalAddress(", "MmGetMdlPfnArray(", "AA_DART_REG_TTBR(", "AA_DART_REG_ERROR",
                     "Ctx->SpkDmaGranted", "AaSdrPageCount(", "Ctx->SpkDmaDesc,"):
            self.assertIn(word, cap)
        self.assertNotIn("WRITE_REGISTER", cap)
        self.assertNotIn("AaRunPlan", cap)
        self.assertNotIn("Packets[buf].Iova", cap)  # the pushed descriptor, not what the driver meant to push
        push = _src("admac.c")
        push = push[push.index("static NTSTATUS AdPushDescriptor("):push.index("NTSTATUS AaAdmacStart(")]
        self.assertLess(push.index("AA_ADMAC_REG_DESC_WRITE"), push.index("AaSpeakerRcptDesc(Ctx, Packet, words);"))

    def test_dart_error_at_the_stop(self):
        # SpkDartRcpt: the DART's fault register and its address registers at the stream start, before the stop (the
        # DMA still runs) and after it.  Reads only: the driver never clears a recorded fault.
        text = _src("speaker_stream.c")
        nc = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        act = nc[nc.index("NTSTATUS AaSpeakerLinkAction("):]
        start = act[act.index("    case AA_SA_FSM_START:"):act.index("    case AA_SA_FSM_STOP:")]
        stop = act[act.index("    case AA_SA_FSM_STOP:"):act.index("    case AA_SA_FSM_UNPREPARE:")]
        self.assertLess(start.index("SpkDmaCapture(Ctx);"), start.index("SpkDartSample(Ctx, AA_SDE_START);"))
        self.assertLess(stop.index("SpkDartSample(Ctx, AA_SDE_BEFORE_STOP);"), stop.index("DataStop("))
        self.assertLess(stop.index("DataStop("), stop.index("SpkDartSample(Ctx, AA_SDE_AFTER_STOP);"))
        fn = nc[nc.index("static VOID SpkDartSample(PAA_DEVICE_CONTEXT Ctx, ULONG Point)\n{"):]
        fn = fn[:fn.index("\n}\n")]
        for word in ("AA_DART_REG_ERROR)", "AA_DART_REG_ERROR_ADDR_LO)", "AA_DART_REG_ERROR_ADDR_HI)", 'L"SpkDartRcpt"',
                     "AaRcptAssign(", "PASSIVE_LEVEL"):
            self.assertIn(word, fn)
        for src in ("speaker_stream.c", "dart.c"):
            self.assertNotRegex(_src(src), r"WRITE_REGISTER_ULONG\([^;]*AA_DART_REG_ERROR")
        cap = nc[nc.index("static VOID SpkDmaCapture(PAA_DEVICE_CONTEXT Ctx)\n{"):]
        self.assertLess(cap.index("++Ctx->SpkDmaSeq"), cap.index("ExAllocatePool2("))  # both receipts name one start

    def test_dart_error_decoder(self):
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("$p.SpkDartRcpt", "'SpkDmaRcpt', 'SpkDartRcpt'", "S-DART VERDICT: ", "'NO FAULT'", "'NEW FAULT DURING THE STREAM'",
                     "'NEW FAULT AT THE STOP'", "'OLD FAULT, NOTHING NEW SEEN'", "'INCOMPLETE'"):
            self.assertIn(word, ps)

    def test_ring_and_address_decoder(self):
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("$p.SpkRingRcpt", "51240", "$p.SpkDmaRcpt", "S-DMA VERDICT: ", "ADDRESSES EQUAL", "ADDRESSES DIFFER",
                     "'SpkRingRcpt', 'SpkDmaRcpt'"):
            self.assertIn(word, ps)

    def test_sense_silent_waveform_check(self):
        # v3: the amp's receive words judged at the lowest volume step (nothing audible): phase-coherent sums over one
        # capture, reset at every SENSE_START; decoder step 1s; the sheet states the pass lines before the run.
        sense = _src("speaker_sense.c")
        start = sense[sense.index("NTSTATUS AaSenseStart("):]
        start = start[:start.index("\n}\n")]
        self.assertLess(start.index("AaSnrCaptureReset(&Ctx->SenseRcpt);"), start.index("AaAdmacPlanStart("))
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("'1s'", "2000", "1296", "1424", "WORDS CORRECT", "WORD ERROR", "HALF LEVEL", "INCONCLUSIVE"):
            self.assertIn(word, ps)
        # v4 (0.1.12.30): the current channels' harmonics too, and the phase of every harmonic
        for word in ("($snVer -eq 4 -and $sn.Length -ge 2576)", "$snVer -ge 3", "2000 + 144 * $v + 16 * $_", "2288 + 144 * $v + 16 * $_",
                     "phase to the tone h2..h10"):
            self.assertIn(word, ps)
        self.assertNotIn("$snVer -eq 3)", ps.replace("($snVer -eq 3 -and", ""))  # nothing v3 has is lost in v4
        sheet = (ROOT / "docs" / "drivers" / "audio" / "SPEAKER_SHEETS.md").read_text()
        sec = sheet[sheet.index("## S-SILENT"):]
        sec = sec[:sec.index("\n## ", 5)]
        for word in ("AA_SENSE_STEP=1s", "-95.5 dB", "60 s", "WORDS CORRECT", "WORD ERROR", "HALF LEVEL",
                     "INCONCLUSIVE", "nothing audible"):
            self.assertIn(word, sec)

    def test_sense_decoder_table_pinned_to_the_c_plans(self):
        # EXP2772's four FAILs were table errors: the decoder's S-SENSE expected values come from the C plans the
        # driver executes (sense_table_dump.c), each a subset of what the plans wrote; the headphone port registers
        # are written by no sense plan and are judged unchanged across BEFORE / STARTED / STOP.
        import subprocess, tempfile
        common = ROOT / "drivers" / "audio" / "common"
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / "std"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(common / "include"),
                            str(common / "tests" / "sense_table_dump.c"), *sorted(str(x) for x in (common / "src").glob("*.c")),
                            "-o", str(exe)], check=True, cwd=ROOT)
            out = subprocess.run([str(exe)], check=True, text=True, capture_output=True).stdout
        self.assertIn("sense_table_dump: done", out)
        plan = {}
        for m in re.finditer(r"^id (\d+) (?:mask (0x[0-9a-f]+) value (0x[0-9a-f]+)|none)$", out, re.M):
            plan[int(m.group(1))] = None if m.group(2) is None else (int(m.group(2), 16), int(m.group(3), 16))
        self.assertEqual(len(plan), 24)
        for hp in (14, 15, 16):
            self.assertIsNone(plan[hp])  # no sense plan writes the headphone port registers
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        table = ps[ps.index("$SnExp = @("):ps.index("# end SnExp")]
        # PowerShell 5.1 reads 0x80000000 and above without the L suffix as a negative Int32 (synthetic run 2026-11-19)
        for lit in re.findall(r"0x[0-9a-f]+L?", table):
            if int(lit.rstrip("L"), 16) >= 0x80000000:
                self.assertTrue(lit.endswith("L"), lit)
        exp = re.findall(r"@\((\d+), (0x[0-9a-f]+)L?, (0x[0-9a-f]+)L?\)", table)
        self.assertGreaterEqual(len(exp), 18)
        for i, mask, value in exp:
            i, mask, value = int(i), int(mask, 16), int(value, 16)
            self.assertIsNotNone(plan[i], i)
            pm, pv = plan[i]
            self.assertEqual(mask & ~pm, 0, i)       # judged bits are bits the plans wrote
            self.assertEqual(value & mask, pv & mask, i)
        for word in ("HP port registers unchanged (BEFORE = STARTED = STOP)", "RX SRAM >= 0x1000"):
            self.assertIn(word, ps)

    def test_amp_snapshot_before_fsm_start(self):
        # Run-order change (architect, after EXP2774): the 32-register TDM/format snapshot after the amp init (and the
        # floor write that follows the release), immediately before FSM_START executes; the 5-register protective
        # read before ACTIVE stays where it is.
        spk = re.sub(r"/\*.*?\*/", "", _src("speaker.c"), flags=re.S)
        dl = spk[spk.index("static VOID DrainLocked("):]
        dl = dl[:dl.index("\n}\n")]
        self.assertLess(dl.index("SsReadBackBefore(&Ctx->Spk, AmpBus(Ctx), a, now)"),
                        dl.index("SsReadBackInit(&Ctx->Spk, AmpBus(Ctx), a, now)"))
        self.assertLess(dl.index("SsReadBackInit(&Ctx->Spk, AmpBus(Ctx), a, now)"), dl.index("SsActionDone("))
        sup = (ROOT / "drivers" / "audio" / "common" / "src" / "speaker_supervisor.c").read_text()
        rb = sup[sup.index("static int ReadBack("):]
        rb = rb[:rb.index("\n}\n")]
        self.assertIn("if (why != SS_RB_PRE_ACTIVE)\n        ReadBackAll(ss, bus, why, now);", rb)
        init = sup[sup.index("int SsReadBackInit("):]
        init = init[:init.index("\n}\n")]
        self.assertIn("a.kind != AA_SA_FSM_START", init)
        self.assertIn("ReadBackAll(ss, bus, SS_RB_PRE_ACTIVE, now);", init)

    def test_every_receipt_carries_the_instance(self):
        # EXP2772: a SpkAmpRcpt from the previous experiment was read as current.  Every REG_BINARY receipt under the
        # service Parameters key goes through AaRcptAssign (the 24-byte instance trailer); AaInstance is written at
        # AddDevice; the decoder compares each receipt's trailer with AaInstance and does not judge a STALE one.
        names = {"StreamRcpt", "PosRcpt", "JackRcpt", "SdzGuardRcpt", "SpkB3Rcpt", "SpkAmpRcpt", "SpkCircuitRcpt",
                 "SpkVolRcpt", "SpkLinkRcpt", "SpkPcmRcpt", "SpkSenseRcpt", "SpkShadowRcpt", "SpkFeedRcpt",
                 "SpkRingRcpt", "SpkDmaRcpt", "SpkDartRcpt"}
        seen = set()
        for src in SOURCES:
            text = src.read_text()
            for m in re.finditer(r"WdfRegistryAssignValue\(key, ([^,]+), REG_BINARY", text):
                self.assertNotIn("Rcpt", m.group(1), src.name)
            for n in names:
                if f'L"{n}' in text:
                    seen.add(n)
            # the files that write these receipts use the trailer helper
            if any(f'L"{n}' in text for n in names):
                self.assertIn("AaRcptAssign(key,", text, src.name)
        self.assertEqual(seen, names)
        drv = (WIN / "src" / "driver.c").read_text()
        add = drv[drv.index("NTSTATUS AaEvtDeviceAdd("):drv.index("VOID AaAddReceipt(")]
        self.assertLess(add.index("RtlZeroMemory(ctx, sizeof(*ctx));"), add.index("AaRcptInstanceInit(ctx);"))
        self.assertIn('L"AaInstance"', drv)
        hdr = (WIN / "include" / "apple_audio_device.h").read_text()
        self.assertIn("#define AA_RCPT_TRAILER_MAGIC 0x4e494141u", hdr)
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        for word in ("$p.AaInstance", "0x4e494141", "'STALE'", "'NO-ID'", "Receipt instances:", "GateLine"):
            self.assertIn(word, ps)

    def test_amp_status_decode_uses_the_linux_names(self):
        # The decoder names the bits tas2770.h names (LAT_INT0 bit 1 OCE, bit 0 OTE; LAT_INT1 bit 3 VBAT_OV, bit 2
        # VBAT_UV, bit 1 brownout) and, since EXP2774, the TI datasheet SLASEM6E fields: INT_LTCH0 bit 2 TDM clock
        # error, TDM_DET 0x77 FS_RATIO[6:3] / FS_RATE_V[2:0] (0x43 = SBCLK/FS 256, 44.1/48 kHz), CLOCK_CFG 0x3c,
        # MISC_IRQ 0x32; any other set bit stays "unnamed".
        ps = (WIN / "scripts" / "d0-receipt-decode.ps1").read_text()
        block = ps[ps.index("$AmpBits = @{"):ps.index("function AmpBitText")]
        self.assertIn("0x24 = @{0 = 'OTE over-temperature'; 1 = 'OCE over-current'; 2 = 'TDM clock error'", block)
        self.assertIn("0x25 = @{0 = 'PDM clock error'; 1 = 'BOUT brownout'; 2 = 'VBAT_UV under-voltage'; 3 = 'VBAT_OV over-voltage'", block)
        self.assertIn("8 = 256", block)
        self.assertIn("3 = '44.1/48 kHz'", block)
        self.assertIn("unnamed bit", ps)
        self.assertIn("$ra = ($val -shr 3) -band 0xf; $rt = $val -band 7", ps)
        self.assertIn("SLASEM6E", ps)
