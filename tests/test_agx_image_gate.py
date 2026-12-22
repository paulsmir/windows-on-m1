"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The output gate returned 0 bytes for a texture view and skipped it: a kernel whose only output is an image was never checked
and never refused. This runs the real agx_d3d12_k48_gate.h on the host (tests/host/k48_gate_host.cpp, a 2-level 3-layer texture
in host memory; the kernel model reads its input, so an image that is not restored before the variant shows up) and the
verdict tool: equal output passes, one wrong texel fails, no change or no usable shape never passes, and the application keeps
our image in every case.
"""
import io
import pathlib
import shutil
import struct
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests")]
import agx_image_gate as ig  # noqa: E402
import agx_k48_gate as g  # noqa: E402
import test_agx_k48_gate_host as host  # noqa: E402


@unittest.skipUnless(host.CXX, "no host C++ compiler")
class ImageGate(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.d = pathlib.Path(tempfile.mkdtemp())
        cls.addClassCleanup(shutil.rmtree, cls.d)
        cls.exe = host.build(host.WINSYS, cls.d)

    def gate(self, mode):
        d = self.d / (mode or "equal")
        d.mkdir()
        out, rec = host.run(self.exe, d, "image", *([mode] if mode else []))
        text = io.StringIO()
        return out, rec, ig.verdict(str(d / "k48gate.bin"), text), text.getvalue(), d / "k48gate.bin"

    def test_equal_output_passes_and_the_application_keeps_ours(self):
        out, rec, v, text, path = self.gate("")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        self.assertEqual(v, "PASS_EXACT", text)
        self.assertIn("APP_IMAGE_OURS 1", out)
        self.assertIn("AFTER_GATE live 0", out)
        self.assertIn("16x8 level 1 layers 1+2 texel 8 bytes", text)
        self.assertIn("ours changed 128 texels, 0 differ", text)
        self.assertIn("buffer views not captured [1]", text)
        self.assertEqual(struct.unpack_from("<2I", path.read_bytes(), 0)[1], 4)

    def test_one_wrong_texel_fails(self):
        out, _, v, text, _ = self.gate("wrong")
        self.assertEqual(v, "FAIL", text)
        self.assertIn("1 texels differ", text)
        self.assertIn("IMAGE_GATE_FIRST layer 2 x 5 y 3", text)
        self.assertIn("APP_IMAGE_OURS 1", out)

    def test_no_change_is_not_a_pass(self):
        self.assertEqual(self.gate("same")[2], "INCONCLUSIVE")

    def test_an_image_it_cannot_capture_refuses(self):
        out, rec, v, _, path = self.gate("badshape")
        self.assertEqual((rec[0][1], rec[0][5], rec[0][6]), ("00000003", "00000009", "00000000"), out)
        self.assertEqual(v, "INCONCLUSIVE")
        self.assertFalse(path.exists())
        self.assertIn("APP_IMAGE_OURS 1", out)

    def test_a_failed_copy_is_not_a_pass(self):
        self.assertEqual(self.gate("failcopy")[2], "INCONCLUSIVE")

    def test_other_profiles_capture_the_image_and_their_verdicts_see_it(self):
        out, rec, _, _, path = self.gate("default")
        self.assertEqual([r[1] for r in rec], ["00000001", "00000002"], out)
        _, regions = g.load(str(path))
        self.assertEqual([r["slot"] for r in regions if r["kind"] == 4], [0])
        self.assertTrue(g.images_equal(regions))
        b = bytearray(path.read_bytes())
        size = 2 * 16 * 8 * 8
        b[-1] ^= 1   # the last region is the image: its last byte belongs to C
        self.assertEqual(len(regions[-1]["data"][2]), size)
        path.write_bytes(b)
        text = io.StringIO()
        self.assertEqual(g.verdict(str(path), out=text), "FAIL", text.getvalue())


if __name__ == "__main__":
    unittest.main()
