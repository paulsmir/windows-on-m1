"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

EXP3297 VP16E/VP16D: copying a D32_FLOAT texture to a buffer returned 3635 and
3800 wrong values of 4096. The staging texture of that copy was linear, but the
copy draws depth into it and the hardware stores depth tiled. The replay below
gives exactly the measured numbers. The projected Asahi modifier selection runs
here for the staging textures of the D3D12, D3D11 and OpenGL drivers.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import local_tree, project
from test_native_resource_layout import function

SOURCE = 'src/gallium/drivers/asahi/agx_pipe.c'

PRELUDE = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define rsrc_debug(...) ((void)0)
#define AGX_DBG_NOCOMPRESS 1
enum {DRM_FORMAT_MOD_LINEAR = 1, DRM_FORMAT_MOD_APPLE_GPU_TILED, DRM_FORMAT_MOD_APPLE_GPU_TILED_COMPRESSED, DRM_FORMAT_MOD_INVALID};
enum {PIPE_BUFFER, PIPE_TEXTURE_1D, PIPE_TEXTURE_1D_ARRAY, PIPE_TEXTURE_2D, PIPE_TEXTURE_2D_ARRAY, PIPE_TEXTURE_RECT, PIPE_TEXTURE_3D};
enum {PIPE_USAGE_DEFAULT, PIPE_USAGE_STAGING};
enum {PIPE_BIND_DEPTH_STENCIL = 1, PIPE_BIND_RENDER_TARGET = 2, PIPE_BIND_SAMPLER_VIEW = 4, PIPE_BIND_SHARED = 8,
      PIPE_BIND_SCANOUT = 16, PIPE_BIND_LINEAR = 32, PIPE_BIND_DISPLAY_TARGET = 64, PIPE_BIND_SHADER_IMAGE = 128};
enum {PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_S8_UINT, PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R9G9B9E5_FLOAT};
struct agx_resource {struct {unsigned bind, usage, format, target, last_level, nr_samples, width0, height0; void *screen;} base;};
static struct {unsigned debug;} device;
#define agx_device(s) (&device)
static bool util_format_is_depth_or_stencil(unsigned f) {return f <= PIPE_FORMAT_S8_UINT;}
static bool util_format_is_compressed(unsigned f) {(void)f; return false;}
static bool ail_can_compress(unsigned f, unsigned w, unsigned h, unsigned s) {(void)f; (void)s; return w >= 16 && h >= 16;}
'''

MAIN = r'''
int main(void) {
   const unsigned L = DRM_FORMAT_MOD_LINEAR, T = DRM_FORMAT_MOD_APPLE_GPU_TILED, C = DRM_FORMAT_MOD_APPLE_GPU_TILED_COMPRESSED;
   const unsigned rt = PIPE_BIND_RENDER_TARGET | PIPE_BIND_SAMPLER_VIEW, st = PIPE_USAGE_STAGING, d = PIPE_USAGE_DEFAULT;
   const struct {const char *name; unsigned bind, usage, format, want;} t[] = {
      {"D3D12 download, D32", rt, st, PIPE_FORMAT_Z32_FLOAT, T},
      {"D3D12 download, D16", rt, st, PIPE_FORMAT_Z16_UNORM, T},
      {"D3D12 upload, D32", PIPE_BIND_SAMPLER_VIEW, st, PIPE_FORMAT_Z32_FLOAT, T},
      {"D3D11 staging, D32", 0, st, PIPE_FORMAT_Z32_FLOAT, T},
      {"D3D11 staging, S8", 0, st, PIPE_FORMAT_S8_UINT, T},
      {"colour staging", rt, st, PIPE_FORMAT_R32_FLOAT, L},
      {"transfer staging", rt | PIPE_BIND_LINEAR, st, PIPE_FORMAT_R32_FLOAT, L},
      {"depth buffer", PIPE_BIND_DEPTH_STENCIL, d, PIPE_FORMAT_Z32_FLOAT, C},
      {"depth texture", PIPE_BIND_SAMPLER_VIEW, d, PIPE_FORMAT_Z32_FLOAT, C},
      {"shared colour", rt | PIPE_BIND_SHARED, d, PIPE_FORMAT_R32_FLOAT, L},
      {"render target", rt, d, PIPE_FORMAT_R32_FLOAT, C}};
   int bad = 0;
   for (unsigned i = 0; i < sizeof(t) / sizeof(t[0]); ++i) {
      struct agx_resource r = {{t[i].bind, t[i].usage, t[i].format, PIPE_TEXTURE_2D, 0, 1, 256, 256, 0}};
      const unsigned got = (unsigned)agx_select_best_modifier(&r);
      if (got != t[i].want) { printf("%s: %u, want %u\n", t[i].name, got, t[i].want); bad = 1; }
   }
   return bad;
}
'''


def run(pipe):
    names = ('agx_linear_allowed', 'agx_twiddled_allowed', 'agx_compression_allowed', 'agx_select_best_modifier')
    body = '\n'.join(('static uint64_t\n' if n.startswith('agx_select') else 'static bool\n') + function(pipe, n) for n in names)
    with tempfile.TemporaryDirectory(prefix='depth-staging-') as td:
        src, exe = Path(td) / 't.c', Path(td) / 't'
        src.write_text(PRELUDE + body + MAIN)
        p = subprocess.run(['clang', '-std=c11', '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                           capture_output=True, text=True)
        if p.returncode:
            raise AssertionError(p.stderr)
        return subprocess.run([str(exe)], capture_output=True, text=True)


def depth(x, y, different):
    """The depth that the VP16E and VP16D steps draw into a 64x64 texture."""
    v = y // 16 * 4 + x // 16
    if not (v % 3 <= x % 16 < 12 and 4 <= y % 16 < 16 - v % 5):
        return 1.0
    return (v + .25 * (1 + v % 2)) / 32 if different else .375


class DepthStagingTiled(unittest.TestCase):
    def test_measured_errors_are_tiled_depth_read_as_rows(self):
        place = {}
        for y in range(64):
            for x in range(64):
                place[sum((x >> b & 1) << 2 * b | (y >> b & 1) << 2 * b + 1 for b in range(6))] = x, y
        for different, measured in ((False, 3635), (True, 3800)):
            # rows of the 256 pixel wide staging texture; the box fills its first 64x64 tile only
            wrong = [(x, y) for y in range(64) for x in range(64) if y * 256 + x not in place or
                     depth(*place[y * 256 + x], different) != depth(x, y, different)]
            self.assertEqual((len(wrong), wrong[0]), (measured, (32, 0)))

    def test_depth_staging_textures_are_tiled(self):
        mesa = local_tree('reference', 'mesa')
        if mesa is None:
            self.skipTest('pinned Mesa unavailable')
        # The harness sees the defect in the pinned source ...
        self.assertIn('D3D12 download, D32: 1, want 2', run((mesa / SOURCE).read_text()).stdout)
        with tempfile.TemporaryDirectory(prefix='depth-staging-project-') as td:
            out = project(Path(td) / 'out')
            if out is None:
                self.skipTest('pinned projection inputs unavailable')
            result = run((out / SOURCE).read_text())
        # ... and not in the source that the build compiles.
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == '__main__':
    unittest.main()
