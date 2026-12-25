"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

The scissor descriptor of the GPU has 16 bits for each edge, a Direct3D
rectangle 32. A left or top edge of 65536 became 0: a rectangle beyond the
target, which hides everything, showed the whole target. In D3D12 a right or
bottom edge of 65536 became 0 too and hid everything. The production functions
of both paths run here up to the descriptor's words; edges up to 65535 must
give the words they always gave.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_d3d10_shader_fields_init import project
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

FIXTURE = r'''
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
using LONG = int; using UINT = unsigned;
#define APIENTRY
#define __in_ecount(n)
#define LOG_ENTRYPOINT()
#define ASSERT(x) ((void)0)
#define PIPE_MAX_VIEWPORTS 16
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define CLAMP(x, lo, hi) ((x) > (lo) ? ((x) > (hi) ? (hi) : (x)) : (lo))
struct RECT { LONG left, top, right, bottom; };
using D3D10_DDI_RECT = RECT;
struct pipe_viewport_state { float scale[3], translate[3]; };
/* STATE */
struct pipe_framebuffer_state { uint16_t width, height; };
static pipe_scissor_state bound;
struct pipe_context { void set_scissor_states(pipe_context *, unsigned, unsigned, const pipe_scissor_state *s) { bound = *s; } };
using D3D10DDI_HDEVICE = pipe_context *;
static pipe_context *CastPipeContext(pipe_context *p) { return p; }
/* EXTENTS */
/* D3D11 */
/* D3D12 */
struct words { uint32_t x, y; bool operator==(const words &o) const { return x == o.x && y == o.y; } };
/* the target is 2560 x 1600, the viewport covers it; the words as the generated pack writes them */
static words pack(const pipe_scissor_state &s) {
    const pipe_viewport_state vp = {{1280, -800, 1}, {1280, 800, 0}};
    const pipe_framebuffer_state fb = {2560, 1600};
    unsigned x0, y0, x1, y1;
    agx_get_scissor_extents(&vp, &s, &fb, &x0, &y0, &x1, &y1);
    return {(uint32_t)((uint64_t)x1 << MAX_X | (uint64_t)x0 << MIN_X), (uint32_t)((uint64_t)y1 << MAX_X | (uint64_t)y0 << MIN_X)};
}
static bool hides(words w) { return (w.x >> 16) >= (w.x & 0xffff) || (w.y >> 16) >= (w.y & 0xffff); }
int main() {
    static const LONG edges[] = {INT_MIN, -65536, -1, 0, 1, 640, 1599, 1600, 2559, 2560, 16383, 16384, 32767, 32768, 65535, 65536, 65537, 131072, INT_MAX};
    int bad = 0;
    pipe_context pipe;
    for (LONG l : edges) for (LONG t : edges) for (LONG r : edges) for (LONG b : edges) {
        const RECT rect = {l, t, r, b};
        const pipe_scissor_state twelve = d3d_scissor(&rect);
        SetScissorRects(&pipe, 1, 0, &rect);
        const words w12 = pack(twelve), w11 = pack(bound);
        /* what is visible, by the rule of Direct3D: left and top belong to the rectangle, right and bottom do not */
        const LONG x0 = MAX2(l, 0), y0 = MAX2(t, 0), x1 = MIN2(r, 2560), y1 = MIN2(b, 1600);
        const bool empty = x0 >= x1 || y0 >= y1;
        bool ok = w12 == w11 && hides(w12) == empty;
        if (!empty) ok = ok && w12 == words{(uint32_t)x0 << 16 | (uint32_t)x1, (uint32_t)y0 << 16 | (uint32_t)y1};
        if (l <= 65535 && t <= 65535 && r <= 65535 && b <= 65535) { /* the words of the plain cast */
            const pipe_scissor_state old = {(uint16_t)MAX2(l, 0), (uint16_t)MAX2(t, 0), (uint16_t)MAX2(r, 0), (uint16_t)MAX2(b, 0)};
            ok = ok && w12 == pack(old) && w11 == pack(old) && !memcmp(&twelve, &old, sizeof(old));
        }
        if (!ok && bad++ < 5) fprintf(stderr, "%d,%d,%d,%d: D3D12 %08x %08x, D3D11 %08x %08x\n", l, t, r, b, w12.x, w12.y, w11.x, w11.y);
    }
    /* full-screen targets, as GravityMark sets them */
    static const LONG sizes[][2] = {{2560, 1600}, {1920, 1080}, {1280, 720}};
    for (auto &size : sizes) {
        const RECT rect = {0, 0, size[0], size[1]};
        SetScissorRects(&pipe, 1, 0, &rect);
        const words want = {(uint32_t)size[0], (uint32_t)size[1]};
        if (!(pack(d3d_scissor(&rect)) == want) || !(pack(bound) == want)) { fprintf(stderr, "%dx%d\n", size[0], size[1]); ++bad; }
    }
    if (bad) fprintf(stderr, "%d rectangles wrong\n", bad);
    return bad != 0;
}
'''


def function(text, name):
    """One function of Mesa, with the return type on the line before its name."""
    at = text.index('\n' + name + '(') + 1
    start = text.rindex('\n', 0, at - 1) + 1
    return text[start:text.index('\n}\n', at) + 3]


class ScissorClamp(unittest.TestCase):
    def test_every_edge_up_to_the_words_of_the_descriptor(self):
        owner = OWNER.read_text()
        with tempfile.TemporaryDirectory(prefix='scissor-') as directory:
            out = project(Path(directory) / 'out')
            if out is None:
                self.skipTest('reference Mesa tree not available')
            reference = Path(os.environ.get('AGX_LOCAL_TREE', ROOT / '.local')) / 'reference/mesa/src'
            fields = (reference / 'asahi/genxml/cmdbuf.xml').read_text()
            fields = fields[fields.index('<struct name="Scissor"'):]
            starts = dict(re.findall(r'<field name="(M\w+ X)" size="16" start="0:(\d+)"', fields[:fields.index('</struct>')]))
            self.assertEqual(set(starts), {'Max X', 'Min X'})
            state = (reference / 'gallium/include/pipe/p_state.h').read_text()
            state = block(state, 'struct pipe_scissor_state') + ';'
            text = (FIXTURE.replace('/* STATE */', state)
                    .replace('/* EXTENTS */', function((out / 'src/gallium/drivers/asahi/agx_state.c').read_text(), 'agx_get_scissor_extents'))
                    .replace('/* D3D11 */', function((out / 'src/gallium/frontends/d3d10umd/Rasterizer.cpp').read_text(), 'SetScissorRects'))
                    .replace('/* D3D12 */', '\n'.join(block(owner, name) for name in (
                        'static unsigned scissor_edge(', 'static struct pipe_scissor_state d3d_scissor('))))
            unit, program = Path(directory) / 'scissor.cpp', Path(directory) / 'scissor'
            unit.write_text(text)
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror', '-Wno-sign-compare',
                            f'-DMAX_X={starts["Max X"]}', f'-DMIN_X={starts["Min X"]}', unit, '-o', program], check=True)
            subprocess.run([program], check=True)


if __name__ == '__main__':
    unittest.main()
