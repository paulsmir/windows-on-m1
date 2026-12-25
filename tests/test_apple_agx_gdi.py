from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[1]
SHARED = ROOT / "drivers" / "apple-agx" / "shared"


class AppleAgxGdiContractTests(unittest.TestCase):
    def test_portable_gdi_contract(self):
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp) / "apple_agx_gdi_test"
            command = [
                os.environ.get("CC", "clang"),
                "-std=c11", "-Wall", "-Wextra", "-Werror",
                "-fsanitize=address,undefined",
                "-I", str(SHARED / "include"),
                str(SHARED / "tests" / "apple_agx_gdi_test.c"),
                str(SHARED / "src" / "apple_agx_gdi.c"),
                str(SHARED / "src" / "apple_agx_memory.c"),
                "-o", str(binary),
            ]
            subprocess.run(command, check=True, cwd=ROOT)
            subprocess.run([str(binary)], check=True, cwd=ROOT)

    def test_baseline_driver_renderkm_is_inert(self):
        windows = ROOT / "drivers" / "apple-agx" / "windows" / "src"
        source = (windows / "fail_closed.c").read_text()
        macro = source[source.index("#define APPLE_AGX_FAIL_CLOSED_2("):]
        macro = macro[:macro.index("\n\n")].replace("\\\n", " ")
        self.assertEqual(
            macro[macro.index("{") + 1 : macro.rindex("}")].split(),
            ["APPLE_AGX_UNUSED(arg1);", "APPLE_AGX_UNUSED(arg2);",
             "return", "STATUS_NOT_SUPPORTED;"])
        self.assertEqual(
            source.count("APPLE_AGX_FAIL_CLOSED_2(AppleAgxDdiRenderKm,"), 1)
        # Fail closed entries promise nothing: no GDI capability is reported.
        for path in windows.glob("*.c"):
            text = path.read_text()
            self.assertNotIn("SupportKernelModeCommandBuffer", text, path.name)
            self.assertNotIn("AppleAgxDmaShadow", text, path.name)

    def test_windows_renderkm_fails_before_dma_shadow_mutation(self):
        gdi = (ROOT / "drivers" / "apple-agx" / "render-admission" / "src" /
               "gdi_windows.c").read_text()
        render = gdi[
            gdi.index("_Use_decl_annotations_ NTSTATUS AdmissionDdiRenderKm(") :
            gdi.index("_Use_decl_annotations_ NTSTATUS AdmissionDdiPatch(")
        ]
        # First writer of the DMA buffer, then the first writer of the shadow.
        prepare = render.index("AdmissionGdiPrepareColorFill(")
        shadow = render.index("AppleAgxDmaShadowInitialize(")
        self.assertLess(prepare, shadow)
        self.assertLess(shadow, render.index("AppleAgxDmaShadowAppend("))
        gates = render[:prepare]
        order = [gates.index(text) for text in (
            "return STATUS_INVALID_PARAMETER;",
            "command->OpCode != DXGK_GDIOP_COLORFILL",
            "command->Command.ColorFill.Rop != DXGK_GDIROPCF_PATCOPY",
            "return STATUS_NOT_SUPPORTED;",
            "AppleAgxDmaShadowIsVirgin(",
            "return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;")]
        self.assertEqual(order, sorted(order))
        self.assertNotIn("return STATUS_NOT_SUPPORTED;", render[prepare:])
        # No refusal comes after a write through the output pointers.
        self.assertIsNone(re.search(r"Args->\w+\s*(=(?!=)|\+=|-=)|"
                                    r"(\+\+|--)Args->", gates))
        self.assertNotRegex(gates, r"Rtl(Zero|Copy|Fill)Memory\([^;]*Args->p(Dma|Patch)")


if __name__ == "__main__":
    unittest.main()
