"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? The OpenGL drivers were built from a Mesa tree whose shader_info.h
holds enum bit-fields that are signed under the Windows ABI (gl_frag_depth_layout UNCHANGED = 4 read back as -4), long
after the D3D trees had been repaired. Every step of the OpenGL build, for all three architectures, must take the
repaired tree, and the recipe must stop on any other shader_info.h, also when a library build of the old tree is left."""
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1] / "drivers/apple-agx"
SCRIPTS = [ROOT / "mesa/scripts" / n for n in ("configure-gl64-nir.ps1", "configure-x86-nir.ps1", "build-x86-nir.ps1")] + \
          [ROOT / "windows/icd" / n for n in ("build-icd-x86.ps1", "build-icd64-from-source.ps1")]
TREE = r"$builderRoot\EXP1811-x64-mesa-projected-source\mesa"
REPAIRED = "551fc36c52943b400bca9a1c7df094f0972609a1c7ba538ce9d3205bc80188ee"
BUILDS = ("nir-x86-gl-unsigned-ndebug", "nir-x64-gl-unsigned-ndebug", "nir-arm64-gl-unsigned-ndebug")


def code(path):
    return re.sub(r"(?m)(^|\s)#.*$", "", path.read_text(encoding="utf-8"))


class OpenGlMesaInput(unittest.TestCase):
    def test_every_step_takes_the_repaired_tree(self):
        for script in SCRIPTS:
            with self.subTest(script=script.name):
                self.assertIn(TREE, code(script))
                self.assertNotIn("AD04-d3d10-frontend-build", code(script))

    def test_no_step_falls_back_to_a_library_build_of_the_old_tree(self):
        for script in SCRIPTS:
            text = code(script).replace("$Architecture", "x64")
            names = set(re.findall(r"nir-(?:x86|x64|arm64)[\w-]*", text))
            with self.subTest(script=script.name):
                self.assertTrue(names)
                self.assertLessEqual(names, set(BUILDS))

    def test_the_recipe_stops_on_another_shader_info(self):
        for script in SCRIPTS:
            text = code(script)
            with self.subTest(script=script.name):
                self.assertIn(REPAIRED, text)
                self.assertRegex(text, r"if\s*\(.*shader_info\.h.*-ne.*\)\s*\{\s*throw")
        # ninja builds what the directory was configured from, not what the script names
        build = code(ROOT / "mesa/scripts/build-x86-nir.ps1")
        self.assertRegex(build, r"meson-info\.json.*\n?.*directories\.source")
        self.assertRegex(build, r"-notmatch 'EXP1811-x64-mesa-projected-source.*\{\s*throw")
        self.assertLess(build.rindex("throw"), build.index("-m ninja"))
        recipe = code(ROOT / "windows/icd/build-icd64-from-source.ps1")
        self.assertIn("ValidateSet('x86','x64','arm64')", recipe)


if __name__ == "__main__":
    unittest.main()
