"""EXP1162 / D3D-G5: a screen advertises multisampling only when its owner asks.

CS 1.6 (GoldSrc) drew into a 4x MSAA framebuffer as soon as the Asahi screen
reported sample counts 2/4, and the G4 batch gate of that time refused every
batch: a black window. D3D-G5: the KMD encodes 2x/4x renders and the gate
admits them; the D3D UMDs and the OpenGL ICD set Backend.Multisample before
the screen exists. Mesa reports OpenGL 3.0 and later only with 4x samples.
Bug caught: a screen advertising MSAA the gate refuses, or an ICD whose
request comes after the screen's capabilities were read (OpenGL 2.1 again).
"""
from pathlib import Path
import unittest

ROOT = Path(__file__).resolve().parents[1]
GENERATOR = ROOT / "drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py"
BATCH = ROOT / "drivers/apple-agx/mesa/winsys/agx_win32_gpuva_batch.c"
D3D = ROOT / "drivers/apple-agx/mesa/winsys/agx_d3d10_windows.cpp"
WGL = ROOT / "drivers/apple-agx/windows/icd/agx_wgl_icd.cpp"


class OwnerAsksForMsaa(unittest.TestCase):
    def test_screen_refuses_msaa_unless_the_owner_asked(self):
        projection = GENERATOR.read_text()
        create = projection[projection.index("AgxWin32AsahiScreenCreate(AGX_WIN32_ASAHI_BACKEND"):]
        line = "if (!backend->Multisample) agx_screen->dev.debug |= AGX_DBG_NOMSAA;"
        self.assertIn(line, create)
        self.assertLess(create.index(line), create.index("agx_init_screen_caps(screen);"))

    def test_the_owners_ask_for_msaa_before_the_screen(self):
        d3d = D3D.read_text()
        # EXP1287 diagnostic: the D3D owner may gate the request by a switch.
        ask = "owner->Backend.Multisample=" if "owner->Backend.Multisample=" in d3d else None
        self.assertIsNotNone(ask)
        self.assertLess(d3d.index(ask),
                        d3d.index("owner->Screen=AgxWin32AsahiScreenCreateForWindows("))
        wgl = WGL.read_text()
        self.assertEqual(wgl.count("a->Backend.Multisample = wgl_multisample();"), 1)
        self.assertLess(wgl.index("a->Backend.Multisample = wgl_multisample();"),
                        wgl.index("a->Screen = AgxWin32AsahiScreenCreateForWindows("))
        self.assertIn('GetEnvironmentVariableA("APPLE_AGX_GL_MSAA"', wgl)

    def test_gate_admits_the_counts_the_screen_advertises(self):
        gate = BATCH.read_text()
        self.assertNotIn("render->samples!=1 ||", gate)
        self.assertIn("(render->samples!=1 && render->samples!=2 && render->samples!=4)", gate)


if __name__ == "__main__":
    unittest.main()
