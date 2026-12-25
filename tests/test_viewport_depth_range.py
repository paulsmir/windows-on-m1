"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

Mesa's agx_upload_viewport_scissor writes one scissor descriptor per viewport
but took every depth range from viewport 0: a draw into viewport 1 to 15 was
clamped to the depth range of viewport 0. The projected loop, exactly as the
build compiles it, runs here with 16 viewports of different depth ranges.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import local_tree, project

SOURCE = 'src/gallium/drivers/asahi/agx_state.c'

PRELUDE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#define AGX_MAX_VIEWPORTS 16
#define AGX_SCISSOR_LENGTH sizeof(struct agx_scissor_packed)
struct pipe_viewport_state {float scale[3], translate[3];};
struct pipe_scissor_state {unsigned minx, miny, maxx, maxy;};
struct agx_scissor_packed {unsigned min_x, min_y, max_x, max_y; float min_z, max_z;};
struct key {unsigned width;};
struct dyn {struct agx_scissor_packed data[AGX_MAX_VIEWPORTS]; unsigned size;};
struct agx_pool {int unused;};
struct agx_context {bool fault;};
struct agx_batch {struct dyn scissor; struct key key; struct agx_context *ctx;};
static inline void AgxWin32AsahiMarkContextFault(struct agx_context *c, unsigned site) {(void)site; c->fault = true;}
static void *util_dynarray_grow_bytes(struct dyn *d, unsigned n, size_t each) {
   assert(n <= AGX_MAX_VIEWPORTS && d->size == 0);
   d->size = n * (unsigned)each; return d->data;
}
static void agx_get_scissor_extents(const struct pipe_viewport_state *vp,
   const struct pipe_scissor_state *ss, const struct key *key, unsigned *minx,
   unsigned *miny, unsigned *maxx, unsigned *maxy) {
   (void)ss; (void)key; *minx = (unsigned)vp->translate[0]; *miny = 0; *maxx = *minx + 8; *maxy = 8;
}
#define agx_pack(dst, T, cfg) \
   for (struct agx_scissor_packed cfg = {0}, *once = (dst); once; *once = cfg, once = NULL)
'''

MAIN = r'''
int main(void) {
   for (unsigned halfz = 0; halfz < 2; ++halfz)
   for (unsigned multi = 0; multi < 2; ++multi) {
      struct pipe_viewport_state vp[AGX_MAX_VIEWPORTS];
      struct agx_context ctx = {0};
      struct agx_batch batch = {.ctx = &ctx};
      for (unsigned i = 0; i < AGX_MAX_VIEWPORTS; ++i) {
         float lo = i / 32.0f, hi = lo + 1.0f / 64.0f;
         if (i & 1) { float t = lo; lo = hi; hi = t; } /* reversed range */
         vp[i] = (struct pipe_viewport_state){.translate = {(float)(16 * i), 0, halfz ? lo : (lo + hi) / 2},
                                              .scale = {4, 4, halfz ? hi - lo : (hi - lo) / 2}};
      }
      upload(NULL, &batch, NULL, vp, NULL, halfz, multi);
      unsigned count = batch.scissor.size / (unsigned)AGX_SCISSOR_LENGTH;
      if (ctx.fault || count != (multi ? 16u : 1u)) return 1;
      for (unsigned i = 0; i < count; ++i) {
         struct agx_scissor_packed s = batch.scissor.data[i];
         if (s.min_x != 16 * i || s.min_z != i / 32.0f || s.max_z != i / 32.0f + 1.0f / 64.0f) {
            fprintf(stderr, "viewport %u: depth %f to %f\n", i, s.min_z, s.max_z);
            return 2;
         }
      }
   }
   return 0;
}
'''


def scissor_loop(text):
    """The function from its signature up to the state upload."""
    start = text.index('\nagx_upload_viewport_scissor(')
    end = text.index('   /* Upload state */', start)
    return ('static void\nupload' + text[start + len('\nagx_upload_viewport_scissor'):end] +
            '   (void)index;\n}\n')


def run(state, viewport_h):
    helper = re.search(r'static inline void\nutil_viewport_zmin_zmax.*?\n\}\n', viewport_h, re.S)
    with tempfile.TemporaryDirectory(prefix='viewport-depth-') as td:
        src, exe = Path(td) / 't.c', Path(td) / 't'
        src.write_text(PRELUDE + helper.group(0) + scissor_loop(state) + MAIN)
        p = subprocess.run(['clang', '-std=c11', '-fsanitize=address,undefined', str(src), '-o', str(exe)],
                           capture_output=True, text=True)
        if p.returncode:
            raise AssertionError(p.stderr)
        return subprocess.run([str(exe)], capture_output=True, text=True)


class ViewportDepthRange(unittest.TestCase):
    def test_every_viewport_keeps_its_own_depth_range(self):
        mesa = local_tree('reference', 'mesa')
        if mesa is None:
            self.skipTest('pinned Mesa unavailable')
        header = (mesa / 'src/gallium/auxiliary/util/u_viewport.h').read_text()
        # The harness sees the defect in the pinned source ...
        self.assertEqual(run((mesa / SOURCE).read_text(), header).returncode, 2)
        with tempfile.TemporaryDirectory(prefix='viewport-project-') as td:
            out = project(Path(td) / 'out')
            if out is None:
                self.skipTest('pinned projection inputs unavailable')
            result = run((out / SOURCE).read_text(), header)
        # ... and not in the source that the build compiles.
        self.assertEqual(result.returncode, 0, result.stderr)


if __name__ == '__main__':
    unittest.main()
