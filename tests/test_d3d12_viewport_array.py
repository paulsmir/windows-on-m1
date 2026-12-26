"""Execute the production recording of D3D12 viewport arrays on the host.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? The list kept viewport 0 only,
so primitives that select another viewport (SV_ViewportArrayIndex) were drawn
with an undefined one. Every viewport and scissor of the last setter call must
reach the draws after it; a recorded draw must keep its set when the list
changes its viewports later; one viewport must cost no allocation; Reset frees
every set; viewports a draw no longer sets become empty in the context.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest
from test_d3d12_view_mapping import block

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
OWNER = ROOT / 'drivers/apple-agx/mesa/winsys/agx_d3d12_windows.cpp'

FIXTURE = r'''
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
using UINT = unsigned; using LONG = int; using SIZE_T = size_t; using UINT64 = uint64_t;
#define VOID void
#define APIENTRY
struct RECT { LONG left, top, right, bottom; };
using D3D12DDI_RECT = RECT;
struct D3D12DDI_VIEWPORT { float TopLeftX, TopLeftY, Width, Height, MinDepth, MaxDepth; };
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
static int live, made;
static void *HeapAlloc(int, int, size_t n) { ++live; ++made; return malloc(n); }
static void HeapFree(int, int, void *p) { --live; free(p); }
static int GetProcessHeap() { return 0; }
#define AGX_LIST_BIT(M) 1ull
/* SET */
struct AgxD3d12CommandList {
    UINT64 state; D3D12DDI_VIEWPORT viewport; RECT scissor;
    AgxD3d12ViewportSet more_viewports, *viewport_set, *viewport_sets;
};
/* DDI */
enum { PIPE_VIEWPORT_SWIZZLE_POSITIVE_X, PIPE_VIEWPORT_SWIZZLE_POSITIVE_Y, PIPE_VIEWPORT_SWIZZLE_POSITIVE_Z, PIPE_VIEWPORT_SWIZZLE_POSITIVE_W };
struct pipe_viewport_state { float scale[3], translate[3]; int swizzle_x, swizzle_y, swizzle_z, swizzle_w; };
struct pipe_scissor_state { unsigned minx, miny, maxx, maxy; };
static pipe_viewport_state bound[16]; static pipe_scissor_state clip[16];
struct pipe_context {
    void set_viewport_states(pipe_context *, unsigned at, unsigned n, const pipe_viewport_state *v) { assert(at + n <= 16); memcpy(bound + at, v, n * sizeof(*v)); }
    void set_scissor_states(pipe_context *, unsigned at, unsigned n, const pipe_scissor_state *v) { assert(at + n <= 16); memcpy(clip + at, v, n * sizeof(*v)); }
};
#define AGX_D3D12_VIEWPORTS 16
struct AGX_D3D12_OWNER { pipe_context *Context; UINT MoreViewports; };
struct AGX_D3D12_DRAW { unsigned MoreViewportCount; const float (*MoreViewports)[6]; const RECT *MoreScissors; };
/* OWNER */
int main() {
    AgxD3d12CommandList list = {}; D3D12DDI_HCOMMANDLIST h = {&list};
    D3D12DDI_VIEWPORT v[20]; RECT r[20];
    for (int i = 0; i < 20; ++i) { v[i] = {float(i), 0, 10.0f + i, 20, 0, 1}; r[i] = {i, i, i + 5, i + 6}; }
    /* one viewport, many scissors: no set */
    RsSetViewports(h, 1, v); RsSetScissorRects(h, 16, r);
    assert(CaptureViewportSet(&list) && !list.viewport_set && !made);
    /* four viewports: shared by the draws until a setter */
    RsSetViewports(h, 4, v);
    assert(CaptureViewportSet(&list)); const AgxD3d12ViewportSet *four = list.viewport_set;
    assert(CaptureViewportSet(&list) && list.viewport_set == four && made == 1 && four->count == 4);
    assert(four->viewport[2].Width == 13.0f && four->viewport[3].Width == 0 && four->scissor[2].left == 3 && four->scissor[14].left == 15);
    /* a later scissor call, fewer rects: a new set, the old one unchanged */
    RsSetScissorRects(h, 2, r);
    assert(CaptureViewportSet(&list) && list.viewport_set != four && made == 2);
    assert(list.viewport_set->scissor[0].left == 1 && !list.viewport_set->scissor[1].right && list.viewport_set->viewport[2].Width == 13.0f);
    assert(four->scissor[2].left == 3);
    /* more than sixteen stay within the arrays */
    RsSetViewports(h, 20, v); RsSetScissorRects(h, 20, r);
    assert(CaptureViewportSet(&list) && list.viewport_set->count == 16 && list.viewport_set->viewport[14].TopLeftX == 15.0f);
    pipe_context pipe; AGX_D3D12_OWNER owner = {&pipe, 0};
    AGX_D3D12_DRAW draw = {3, reinterpret_cast<const float (*)[6]>(four->viewport), four->scissor};
    set_more_viewports(&owner, &draw);
    assert(owner.MoreViewports == 3 && bound[3].scale[0] == 6.5f && bound[3].scale[1] == -10.0f && bound[3].translate[0] == 9.5f && clip[3].maxx == 8);
    AGX_D3D12_DRAW one = {};
    set_more_viewports(&owner, &one);
    assert(!owner.MoreViewports && bound[3].scale[0] == 0 && !clip[3].maxx);
    /* back to one viewport, then Reset */
    RsSetViewports(h, 1, v);
    assert(CaptureViewportSet(&list) && !list.viewport_set);
    FreeViewportSets(&list);
    assert(!live && !list.viewport_sets);
    return 0;
}
'''


class ViewportArray(unittest.TestCase):
    def test_every_viewport_reaches_the_draws_that_follow_it(self):
        ddi, owner = DDI.read_text(), OWNER.read_text()
        record = 'static constexpr UINT kViewports = 16;\n' + block(ddi, 'struct AgxD3d12ViewportSet {') + ';'
        setters = '\n'.join(block(ddi, name) for name in (
            'static void FreeViewportSets(', 'static bool CaptureViewportSet(',
            'static VOID APIENTRY RsSetViewports(', 'static VOID APIENTRY RsSetScissorRects('))
        context = '\n'.join(block(owner, name) for name in (
            'static struct pipe_viewport_state d3d_viewport(', 'static unsigned scissor_edge(',
            'static struct pipe_scissor_state d3d_scissor(',
            'static void set_more_viewports('))
        text = FIXTURE.replace('/* SET */', record).replace('/* DDI */', setters).replace('/* OWNER */', context)
        with tempfile.TemporaryDirectory() as directory:
            unit, program = Path(directory) / 'viewports.cpp', Path(directory) / 'viewports'
            unit.write_text(text)
            subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-Wall', '-Werror',
                            '-fsanitize=address,undefined', unit, '-o', program], check=True)
            subprocess.run([program], check=True)

    def test_recording_captures_before_it_uses_the_set(self):
        ddi = DDI.read_text()
        draw = block(ddi, 'static void RecordDraw(')
        self.assertLess(draw.index('CaptureViewportSet(list)'), draw.index('draw.viewport_set = list->viewport_set;'))
        indirect = ddi[ddi.index('/* C31: the list state and signature at this call */'):]
        self.assertLess(indirect.index('CaptureViewportSet(list)'), indirect.index('CopyListState(&state.list, list)'))
        self.assertIn('FreeViewportSets(list);', block(ddi, 'static VOID APIENTRY ResetCommandList('))
        self.assertIn('FreeViewportSets(list);', block(ddi, 'static VOID APIENTRY DestroyCommandList('))


if __name__ == '__main__':
    unittest.main()
