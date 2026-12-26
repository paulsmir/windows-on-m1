"""EXP1330: ClearView clears rectangles without pipe->clear_render_target.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH? with FL 11_0 reported, dwm.exe, LogonUI and M365Copilot
faulted at address 0 (reject-null-call: the UMD at the ClearView rectangle
loop, called from d3d11 on behalf of d2d1). ClearView called
pipe->clear_render_target for each rectangle, and Asahi implements no
clear_render_target (and no scissored clears). The rectangles are cleared
through the winsys blitter helper, once per non-empty rectangle, with the
colour converted for the view's format; a helper failure is refused, the
whole-view clears use the unconditional blitter path, and typed UAVs
route through their view-aware helper. A depth-stencil view was refused,
which removes the device: its depth is cleared to Color[0] in the same
rectangles and slices, clamped to 0..1 (not a number: 0). Runs the real ClearView against stubs.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "drivers/apple-agx/mesa/d3d11/agx_wddm2_ddi.cpp"

PROGRAM = r'''
#include <cassert>
#include <cstdint>
#include <climits>
#include <vector>
typedef long HRESULT; typedef unsigned UINT; typedef float FLOAT; typedef void VOID; typedef long LONG;
#define APIENTRY
#define E_INVALIDARG ((HRESULT)0x80070057L)
#define E_NOTIMPL ((HRESULT)0x80004001L)
#define E_FAIL ((HRESULT)0x80004005L)
enum D3D11DDI_HANDLETYPE { D3D10DDI_HT_RENDERTARGETVIEW = 4, D3D10DDI_HT_DEPTHSTENCILVIEW = 5, D3D11DDI_HT_UNORDEREDACCESSVIEW = 13, OTHER = 99 };
struct D3D10DDI_HDEVICE { void *pDrvPrivate; };
struct D3D10DDI_HRENDERTARGETVIEW { void *pDrvPrivate; };
struct D3D10DDI_HDEPTHSTENCILVIEW { void *pDrvPrivate; };
struct D3D11DDI_HUNORDEREDACCESSVIEW { void *pDrvPrivate; };
struct D3D10_DDI_RECT { LONG left, top, right, bottom; };
enum pipe_format { FMT_UNORM, FMT_UINT, FMT_SINT };
union pipe_color_union { float f[4]; int i[4]; unsigned ui[4]; };
enum { PIPE_BUFFER };
struct pipe_resource { unsigned target; };
struct pipe_surface { pipe_format format; pipe_resource *texture; unsigned first_layer,last_layer; };
static unsigned pipe_surface_width(pipe_surface*){return 64;}
static unsigned pipe_surface_height(pipe_surface*){return 32;}
struct pipe_context { void (*clear_render_target)(pipe_context *, pipe_surface *, const pipe_color_union *,
  unsigned, unsigned, unsigned, unsigned, bool); };
struct Device { pipe_context *pipe; };
struct RenderTargetView { pipe_surface surface; UINT buffer_first_element,buffer_num_elements; };
struct DepthStencilView { pipe_surface surface; };
static DepthStencilView *CastDepthStencilView(D3D10DDI_HDEPTHSTENCILVIEW h) { return static_cast<DepthStencilView *>(h.pDrvPrivate); }
static bool AgxD3d11ClearBufferRtv(Device*,RenderTargetView*,const pipe_color_union*,UINT,UINT){assert(false);return false;}
static Device *CastDevice(D3D10DDI_HDEVICE h) { return static_cast<Device *>(h.pDrvPrivate); }
static RenderTargetView *CastRenderTargetView(D3D10DDI_HRENDERTARGETVIEW h) {
  return static_cast<RenderTargetView *>(h.pDrvPrivate); }
static bool util_format_is_pure_integer(pipe_format f) { return f != FMT_UNORM; }
static bool util_format_is_pure_sint(pipe_format f) { return f == FMT_SINT; }
static unsigned refusals, wholeClears, uavClears;
static void refuse(D3D10DDI_HDEVICE, const char *, HRESULT, UINT) { ++refusals; }
struct Rect { unsigned x, y, w, h; pipe_color_union c; };
static std::vector<Rect> cleared; static bool helperFails;
static int AgxD3d10WindowsClearRenderTargetRect(pipe_context *p, pipe_surface *s, const pipe_color_union *c,
    UINT x, UINT y, UINT w, UINT h) {
  assert(p && s && c && s->first_layer==s->last_layer); if (helperFails) return 0; cleared.push_back({x, y, w, h, *c}); return 1; }
struct DepthRect { double z; unsigned layer, x, y, w, h; };
static std::vector<DepthRect> depths;
static int AgxD3d10WindowsClearDepthRect(pipe_context *p, pipe_surface *s, double z, UINT x, UINT y, UINT w, UINT h) {
  assert(p && s->first_layer==s->last_layer); if (helperFails) return 0; depths.push_back({z, s->first_layer, x, y, w, h}); return 1; }
static void wholeRtv(D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW, FLOAT *) { ++wholeClears; }
static void wholeUav(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW, const FLOAT *) { ++uavClears; }
static struct { void (*pfnClearRenderTargetView)(D3D10DDI_HDEVICE, D3D10DDI_HRENDERTARGETVIEW, FLOAT *);
  void (*pfnClearUnorderedAccessViewFloat)(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW, const FLOAT *); }
  base11 = {wholeRtv, wholeUav};
static bool AgxD3d11ClearUavView(D3D10DDI_HDEVICE, D3D11DDI_HUNORDEREDACCESSVIEW, const FLOAT*, const D3D10_DDI_RECT*, UINT){++uavClears;return true;}
@@FUNCTION@@
int main() {
  (void)base11;
  pipe_context pipe = {nullptr};  /* Asahi: no clear_render_target */
  Device dev = {&pipe}; D3D10DDI_HDEVICE h = {&dev};
  RenderTargetView rtv = {{FMT_UNORM}};
  const FLOAT color[4] = {0.25f, 0.5f, 0.75f, 1.0f};
  D3D10_DDI_RECT rects[3] = {{1, 2, 33, 18}, {5, 5, 5, 9}, {0, 0, 32, 32}};
  ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, &rtv, color, rects, 3);
  assert(cleared.size() == 2 && refusals == 0);
  assert(cleared[0].x == 1 && cleared[0].y == 2 && cleared[0].w == 32 && cleared[0].h == 16);
  assert(cleared[0].c.f[1] == 0.5f && cleared[1].w == 32 && cleared[1].h == 32);
  /* Integer views get converted, saturated values. */
  RenderTargetView urtv = {{FMT_UINT}}, irtv = {{FMT_SINT}};
  const FLOAT ic[4] = {3.0f, -1.0f, 5e9f, 0.0f / 0.0f};
  cleared.clear(); ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, &urtv, ic, rects, 1);
  assert(cleared[0].c.ui[0] == 3u && cleared[0].c.ui[1] == 0u && cleared[0].c.ui[2] == UINT32_MAX &&
         cleared[0].c.ui[3] == 0u);
  cleared.clear(); ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, &irtv, ic, rects, 1);
  assert(cleared[0].c.i[0] == 3 && cleared[0].c.i[1] == -1 && cleared[0].c.i[2] == INT32_MAX &&
         cleared[0].c.i[3] == 0);
  /* Whole ClearView is unconditional; each selected slice gets its full extent. */
  cleared.clear();rtv.surface.first_layer=2;rtv.surface.last_layer=4;
  ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, &rtv, color, nullptr, 0);
  assert(wholeClears == 0 && cleared.size()==3);
  for(const auto &r:cleared) assert(r.x==0 && r.y==0 && r.w==64 && r.h==32);
  rtv.surface.first_layer=rtv.surface.last_layer=0;
  /* A helper failure is refused. */
  helperFails = true; ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, &rtv, color, rects, 1);
  assert(refusals == 1); helperFails = false;
  /* Both whole and rectangular UAV clears route to the typed owner. */
  ClearView(h, D3D11DDI_HT_UNORDEREDACCESSVIEW, &rtv, color, nullptr, 0);
  assert(uavClears == 1);
  ClearView(h, D3D11DDI_HT_UNORDEREDACCESSVIEW, &rtv, color, rects, 1);
  ClearView(h, OTHER, &rtv, color, nullptr, 0);
  ClearView(h, D3D10DDI_HT_RENDERTARGETVIEW, nullptr, color, nullptr, 0);
  assert(refusals == 3 && uavClears == 2);
  /* depth: every slice, each non-empty rectangle, Color[0] alone */
  DepthStencilView dsv = {{FMT_UNORM, nullptr, 1, 2}}; cleared.clear();
  ClearView(h, D3D10DDI_HT_DEPTHSTENCILVIEW, &dsv, color, nullptr, 0);
  assert(depths.size() == 2 && depths[0].layer == 1 && depths[1].layer == 2);
  for (const auto &d : depths) assert(d.z == 0.25 && !d.x && !d.y && d.w == 64 && d.h == 32);
  depths.clear(); ClearView(h, D3D10DDI_HT_DEPTHSTENCILVIEW, &dsv, color, rects, 3);
  assert(depths.size() == 4 && depths[1].layer == 2 && depths[1].x == 1 && depths[1].y == 2 && depths[1].w == 32 && depths[1].h == 16 && depths[3].w == 32);
  const float in[] = {-2.0f, 0.0f, 1.0f, 7.0f, 0.0f / 0.0f}; const double out[] = {0.0, 0.0, 1.0, 1.0, 0.0};
  for (unsigned i = 0; i < 5; ++i) { const FLOAT c[4] = {in[i], 0.5f, 0.5f, 0.5f}; depths.clear();
    ClearView(h, D3D10DDI_HT_DEPTHSTENCILVIEW, &dsv, c, rects, 1); assert(depths.size() == 2 && depths[0].z == out[i]); }
  assert(cleared.empty() && refusals == 3 && uavClears == 2);
  depths.clear(); helperFails = true; ClearView(h, D3D10DDI_HT_DEPTHSTENCILVIEW, &dsv, color, nullptr, 0); assert(refusals == 4 && depths.empty());
  return 0;
}
'''


class Wddm2ClearViewRects(unittest.TestCase):
    def test_rectangles_use_the_winsys_clear(self):
        text = SRC.read_text()
        function = re.search(r"void APIENTRY\nClearView\(.*?\n\}", text, re.S).group(0)
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "c.cpp"; exe = Path(tmp) / "c"
            src.write_text(PROGRAM.replace("@@FUNCTION@@", function))
            subprocess.run([os.environ.get("CXX", "clang++"), "-std=c++17", "-Wall", "-Werror",
                            "-Wno-unused-function", "-fsanitize=address,undefined", str(src), "-o", str(exe)],
                           check=True)
            ran = subprocess.run([str(exe)], capture_output=True, text=True, timeout=30)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)


if __name__ == "__main__":
    unittest.main()
