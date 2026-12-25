"""D3D11 planar formats and video processor: colour arithmetic, plane layouts
and the embedded shader.

WHAT REAL BUG OR INVARIANT WILL THESE TESTS CATCH? A wrong matrix, range or
bit position shows as a colour cast nobody reports as a driver defect; a
wrong plane offset or chroma position as shifted colours; a stale
agx_video_cs.h as a shader reading constants from the wrong place. The
expected values are computed here from the standards' definitions (forward
RGB -> Y'CbCr, quantized), not from the header's inverse.
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
D3D11 = ROOT / "drivers/apple-agx/mesa/d3d11"
CONTAINER = ROOT / "tests/fixtures/dxbc/cs50video.dxbc"

PROGRAM = r'''
#include <stdio.h>
#include <stdlib.h>
#include "agx_video_math.h"
int main(int argc, char **argv) {
   const char *what = argv[1];
   int a[16] = {0};
   for (int i = 2; i < argc && i < 18; ++i) a[i - 2] = atoi(argv[i]);
   if (what[0] == 'c') { /* space bits padding -> matrix */
      struct agx_video_colour c; float m[3][4];
      if (!agx_video_dxgi_colour(a[0], &c)) { puts("none"); return 0; }
      agx_video_to_rgb(&c, agx_video_unorm_depth(a[1], a[2]), m);
      for (int i = 0; i < 12; ++i) printf("%.9g ", m[i / 4][i % 4]);
   } else if (what[0] == 'r') { /* space bits -> scale offset */
      struct agx_video_colour c; float out[2];
      if (!agx_video_dxgi_colour(a[0], &c)) return 1;
      agx_video_from_rgb(&c, a[1], out);
      printf("%.9g %.9g", out[0], out[1]);
   } else if (what[0] == 'l') { /* component w h pitch */
      struct agx_video_planes p;
      if (!agx_video_plane_layout(a[0], a[1], a[2], &p)) { puts("none"); return 0; }
      printf("%u %u %u %u %u %u %llu", p.element[0], p.width[0], p.height[0], p.element[1], p.width[1],
             p.height[1], (unsigned long long)agx_video_plane_offset(1, a[3], p.height[0]));
   } else if (what[0] == 'b') { /* plane l t r b */
      unsigned in[4] = {a[1], a[2], a[3], a[4]}, out[4];
      if (!agx_video_plane_box(a[0], in, out)) { puts("none"); return 0; }
      printf("%u %u %u %u", out[0], out[1], out[2], out[3]);
   } else if (what[0] == 'g') { /* src[4] dst[4] rotation planar topleft w h */
      struct agx_video_constants k;
      memset(&k, 0, sizeof(k));
      struct agx_video_rect s = {a[0], a[1], a[2], a[3]}, d = {a[4], a[5], a[6], a[7]};
      agx_video_sampling(&k, s, d, a[8], a[11], a[12], a[9], a[10]);
      const float *f = (const float *)&k;
      for (int i = 0; i < 24; ++i) printf("%.9g ", f[i]);
   } else if (what[0] == 'p') {
      float m[3][4];
      if (!agx_video_primaries(a[0], a[1], m)) { puts("none"); return 0; }
      for (int i = 0; i < 12; ++i) printf("%.9g ", m[i / 4][i % 4]);
   } else if (what[0] == 'a') { /* enabled pixel-alpha planar-percent */
      float out[2];
      const bool blends = agx_video_blend(a[0], a[1], a[2] / 100.0f, out);
      printf("%g %g %d", out[0], out[1], blends);
   } else if (what[0] == 'z') printf("%zu", sizeof(struct agx_video_constants));
   return 0;
}
'''
WEIGHTS = {"601": (0.299, 0.114), "709": (0.2126, 0.0722), "2020": (0.2627, 0.0593)}


def encode(rgb, matrix, limited, bits):
    """The integer codes {Y', Cb, Cr} of R'G'B' in 0..1 (BT.601/709/2020)."""
    kr, kb = WEIGHTS[matrix]
    r, g, b = rgb
    y = kr * r + (1 - kr - kb) * g + kb * b
    cb, cr = (b - y) / (2 * (1 - kb)), (r - y) / (2 * (1 - kr))
    unit, top = 1 << (bits - 8), (1 << bits) - 1
    if limited:
        codes = 219 * unit * y + 16 * unit, 224 * unit * cb + 128 * unit, 224 * unit * cr + 128 * unit
    else:
        codes = top * y, top * cb + 128 * unit, top * cr + 128 * unit
    return [min(max(round(c), 0), top) for c in codes]


class D3d11VideoMath(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="d3d11-video-math-")
        cls.addClassCleanup(cls.tmp.cleanup)
        source = Path(cls.tmp.name) / "math.c"
        source.write_text(PROGRAM)
        cls.binary = Path(cls.tmp.name) / "math"
        subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                        "-I", str(D3D11), str(source), "-o", str(cls.binary), "-lm"], check=True)

    def ask(self, *args):
        text = subprocess.run([str(self.binary), *map(str, args)], check=True, timeout=10,
                              capture_output=True, text=True).stdout.strip()
        return None if text == "none" else [float(v) for v in text.split()]

    def test_every_matrix_range_and_depth_decodes_the_standard_encoding(self):
        colours = [(0, 0, 0), (1, 1, 1), (1, 0, 0), (0, 1, 0), (0, 0, 1), (.5, .5, .5), (.2, .6, .9)]
        # DXGI_COLOR_SPACE_TYPE: (matrix, limited)
        spaces = {5: ("601", False), 6: ("601", True), 7: ("601", False), 8: ("709", True),
                  9: ("709", False), 10: ("2020", True), 11: ("2020", False), 15: ("2020", True),
                  22: ("709", True), 23: ("2020", True), 24: ("2020", True)}
        for space, (matrix, limited) in spaces.items():
            for bits, padding in ((8, 0), (10, 6), (16, 0)):   # NV12, P010, P016
                m = self.ask("c", space, bits, padding)
                for rgb in colours:
                    codes = encode(rgb, matrix, limited, bits)
                    sample = [(c << padding) / ((1 << (bits + padding)) - 1) for c in codes] + [1]
                    for row in range(3):
                        value = sum(m[4 * row + i] * sample[i] for i in range(4))
                        self.assertAlmostEqual(value, rgb[row], delta=2.2 / (1 << bits) + 2e-6,
                                               msg=(space, bits, rgb, row))

    def test_rgb_ranges_round_trip(self):
        self.assertEqual(self.ask("r", 0, 8), [1, 0])
        scale, offset = self.ask("r", 2, 8)
        self.assertAlmostEqual(offset * 255, 16, places=4)
        self.assertAlmostEqual((scale + offset) * 255, 235, places=4)
        scale, offset = self.ask("r", 2, 10)
        self.assertAlmostEqual(offset * 1023, 64, places=3)
        self.assertAlmostEqual((scale + offset) * 1023, 940, places=3)
        m = self.ask("c", 2, 8, 0)                  # studio RGB input
        self.assertAlmostEqual(m[0] * 235 / 255 + m[3], 1, places=5)
        self.assertAlmostEqual(m[0] * 16 / 255 + m[3], 0, places=5)

    def test_spaces_that_need_tone_mapping_are_refused(self):
        for space in (1, 4, 12, 13, 14, 16, 18, 19, 25, 255):
            self.assertIsNone(self.ask("c", space, 10, 6), space)

    def test_primaries_keep_white_and_invert_each_other(self):
        self.assertIsNone(self.ask("p", 1, 1))
        wide, narrow = self.ask("p", 0, 1), self.ask("p", 1, 0)
        for m in (wide, narrow):
            for row in range(3):
                self.assertAlmostEqual(sum(m[4 * row:4 * row + 3]), 1, places=4)
        for r in range(3):
            for c in range(3):
                self.assertAlmostEqual(sum(narrow[4 * r + k] * wide[4 * k + c] for k in range(3)),
                                       float(r == c), places=4)

    def test_blending_is_off_until_enabled(self):
        """BGRA pictures whose alpha nobody wrote are 0 there: with blending always on they vanished."""
        for pixel_alpha in (0, 1):
            self.assertEqual(self.ask("a", 0, pixel_alpha, 25), [1, 0, 0])
        self.assertEqual(self.ask("a", 1, 1, 100), [1, 1, 1])
        self.assertEqual(self.ask("a", 1, 0, 100), [1, 0, 0])
        self.assertEqual(self.ask("a", 1, 0, 25), [0.25, 0, 1])

    def test_plane_layout(self):
        self.assertEqual(self.ask("l", 1, 1920, 1080, 2048), [1, 1920, 1080, 2, 960, 540, 2048 * 1080])
        self.assertEqual(self.ask("l", 2, 64, 34, 256), [2, 64, 34, 4, 32, 17, 256 * 34])
        for w, h in ((0, 2), (3, 2), (2, 5)):
            self.assertIsNone(self.ask("l", 1, w, h, 256))
        self.assertEqual(self.ask("b", 0, 2, 4, 10, 20), [2, 4, 10, 20])
        self.assertEqual(self.ask("b", 1, 2, 4, 10, 20), [1, 2, 5, 10])
        self.assertIsNone(self.ask("b", 1, 1, 4, 10, 20))

    def sampling(self, source, dest, rotation=0, planar=1, top_left=0, size=(64, 32)):
        return self.ask("g", *source, *dest, rotation, planar, top_left, *size)

    def test_geometry_maps_corners_and_rotations(self):
        source, dest = (8, 4, 40, 20), (100, 50, 116, 58)
        for rotation, corners in {     # output corners TL, TR, BR in the source
                0: ((8, 4), (40, 4), (40, 20)), 1: ((8, 20), (8, 4), (40, 4)),
                2: ((40, 20), (8, 20), (8, 4)), 3: ((40, 4), (40, 20), (8, 20))}.items():
            k = self.sampling(source, dest, rotation)
            for (x, y), (u, v) in zip(((100, 50), (116, 50), (116, 58)), corners):
                self.assertAlmostEqual(k[0] * x + k[1] * y + k[2], u, places=3, msg=rotation)
                self.assertAlmostEqual(k[4] * x + k[5] * y + k[6], v, places=3, msg=rotation)

    def test_unscaled_chroma_is_left_sited_and_stays_inside_the_source(self):
        k = self.sampling((0, 0, 64, 32), (0, 0, 64, 32))
        self.assertEqual((k[3], k[7]), (1, 1))
        # luma texel 2i lies on chroma texel i horizontally (left siting) ...
        for i in range(4):
            u = (2 * i + .5) * .5 + k[18]
            self.assertAlmostEqual(u, i + .5)
            # ... and rows 2i and 2i + 1 lie a quarter above and below it
            self.assertAlmostEqual((2 * i + .5) * .5 + k[19], i + .25)
            self.assertAlmostEqual((2 * i + 1.5) * .5 + k[19], i + .75)
        self.assertEqual(self.sampling((0, 0, 64, 32), (0, 0, 64, 32), top_left=1)[19], .25)
        k = self.sampling((8, 4, 40, 20), (0, 0, 8, 8))
        self.assertEqual(k[8:16], [8.5, 4.5, 39.5, 19.5, 4.5, 2.5, 19.5, 9.5])
        self.assertEqual((k[3], k[7]), (2, 1))      # 4:1 and 2:1 shrinking

    def test_the_constants_match_the_shader_registers(self):
        self.assertEqual(self.ask("z"), [16 * 16])
        text = (D3D11 / "agx_video_cs.hlsl").read_text()
        block = text[text.index("cbuffer constants"):text.index("};")]
        shader = re.findall(r"(\w+)(?:\[(\d)\])?(?=[,;])", block)
        header = (D3D11 / "agx_video_math.h").read_text()
        struct = header[header.index("struct agx_video_constants {"):]
        fields = re.findall(r"^   (?:float|int32_t) (\w+)(?:\[(\d)\])?\[4\];", struct[:struct.index("\n};")], re.M)
        self.assertEqual(shader, fields)

    def test_the_embedded_shader_is_the_one_in_the_tree(self):
        header = (D3D11 / "agx_video_cs.h").read_text()
        digest = hashlib.sha256((D3D11 / "agx_video_cs.hlsl").read_bytes()).hexdigest()
        self.assertIn("source sha256 " + digest, header)
        spec = importlib.util.spec_from_file_location(
            "embed_video_cs", ROOT / "drivers/apple-agx/mesa/scripts/embed-video-cs.py")
        embed = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(embed)
        tokens = [int(t, 16) for t in re.findall(r"0x([0-9a-f]{8}),", header)]
        self.assertEqual(tokens, list(embed.shader_tokens(CONTAINER.read_bytes())))


if __name__ == "__main__":
    unittest.main()
