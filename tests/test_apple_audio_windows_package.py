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

    def test_only_one_circuit_is_created(self):
        text = "\n".join(s.read_text() for s in SOURCES)
        self.assertEqual(len(re.findall(r"\bAcxCircuitCreate\s*\(", text)), 1)
        self.assertEqual(len(re.findall(r"\bAcxDeviceAddCircuit\s*\(", text)), 1)
        self.assertIn("AcxCircuitTypeRender", text)
        self.assertNotIn("AcxCircuitTypeCapture", text)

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
        d0exit = device.split("NTSTATUS AaEvtD0Exit", 1)[1]
        self.assertIn("AaHeadphoneQuiesce(ctx)", d0exit)


if __name__ == "__main__":
    unittest.main()
