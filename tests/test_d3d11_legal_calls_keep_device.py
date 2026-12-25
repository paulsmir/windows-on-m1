"""Legal D3D10/11 calls must not reach pfnSetErrorCb with a removing code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
The runtime removes the device for every code a DDI is not allowed to report
(WDK "Handling Errors"). Create* and OpenResource may report only
E_OUTOFMEMORY and a removed device, but refusals reported E_NOTIMPL. Two legal
calls were refused as well: UpdateSubresource of a 2x2 block-compressed level
with its 4x4 box, and a copy inside one buffer (D3D11.1). Runs the driver's
own code against stubs.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MESA = ROOT / "drivers/apple-agx/mesa"
SCRIPT = (MESA / "scripts/build-native-asahi-state.py").read_text()
WDDM2 = (MESA / "d3d11/agx_wddm2_ddi.cpp").read_text()
PLANAR = (MESA / "d3d11/agx_d3d11_planar.cpp").read_text()


def cut(text, start, end):
    begin = text.index(start)
    return text[begin:text.index(end, begin)]


def run(source):
    with tempfile.TemporaryDirectory(prefix="d3d11-legal-") as tmp:
        path = Path(tmp) / "case.cpp"
        path.write_text(source)
        binary = Path(tmp) / "case"
        subprocess.run([os.environ.get("CC", "clang"), "-x", "c++", "-std=c++17",
                        "-Wno-everything", str(path), "-lc++", "-o", str(binary)], check=True)
        subprocess.run([str(binary)], check=True, timeout=10)


REFUSAL = r'''
#include <cassert>
#include <cstring>
typedef long long HRESULT;
#define E_NOTIMPL 0x80004001LL
#define E_INVALIDARG 0x80070057LL
#define E_FAIL 0x80004005LL
#define E_OUTOFMEMORY 0x8007000ELL
#define REMOVED 0x887A0005LL
static bool removes;
static bool AgxD3d10WindowsDiagnosticSwitch(const char *) { return removes; }
BODY
int main() {
  const char *creates[] = {"CreateResource", "CreateShaderResourceView",
                           "create_tessellation_shader", "OpenResource"};
  for (const char *name : creates) {
    assert(AgxCreateRefusal(name, E_NOTIMPL) == E_OUTOFMEMORY);
    assert(AgxCreateRefusal(name, E_INVALIDARG) == E_OUTOFMEMORY);
    assert(AgxCreateRefusal(name, E_FAIL) == E_OUTOFMEMORY);
    assert(AgxCreateRefusal(name, REMOVED) == REMOVED); /* a lost device stays lost */
  }
  assert(AgxCreateRefusal("DrawIndexed", E_NOTIMPL) == E_NOTIMPL);
  assert(AgxCreateRefusal("ResourceMap", E_FAIL) == E_FAIL);
  removes = true;
  assert(AgxCreateRefusal("CreateResource", E_NOTIMPL) == E_NOTIMPL);
  return 0;
}
'''

UPDATE = r'''
#include <cassert>
struct Box { long left, top, front, right, bottom, back; };
struct Res { int format; };
struct Out { unsigned x, y, z, width, height, depth; };
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define E_INVALIDARG 1
static unsigned util_format_get_blockwidth(int f) { return f ? 4u : 1u; }
static unsigned util_format_get_blockheight(int f) { return f ? 4u : 1u; }
static unsigned errors, hDevice;
static void SetError(unsigned, int) { ++errors; }
EXTENT
static void update(int format, unsigned width, unsigned height, Box in, Out *out) {
  Res value = {format}, *dst = &value; Box *pDstBox = &in; Out box = {};
  unsigned depth = 1, layer = 0;
  BODY
  *out = box;
}
int main() {
  Out out = {};
  update(1, 2, 2, {0, 0, 0, 4, 4, 1}, &out);
  assert(!errors && out.width == 2 && out.height == 2);
  update(1, 6, 6, {4, 4, 0, 8, 8, 1}, &out);
  assert(!errors && out.x == 4 && out.width == 2 && out.height == 2);
  update(0, 16, 16, {4, 4, 0, 16, 8, 1}, &out);
  assert(!errors && out.width == 12 && out.height == 4);
  update(0, 2, 2, {0, 0, 0, 4, 4, 1}, &out);  assert(errors == 1);
  update(1, 2, 2, {4, 0, 0, 8, 4, 1}, &out);  assert(errors == 2);
  return 0;
}
'''

COPY = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
typedef unsigned UINT; typedef long LONG;
enum { PIPE_BUFFER, PIPE_TEXTURE_2D, PIPE_TEXTURE_3D, PIPE_TEXTURE_1D_ARRAY,
  PIPE_TEXTURE_2D_ARRAY, PIPE_TEXTURE_CUBE, PIPE_TEXTURE_CUBE_ARRAY, PIPE_USAGE_DEFAULT };
#define E_OUTOFMEMORY 1
struct D3D10DDI_HDEVICE { void *pDrvPrivate; };
struct D3D10DDI_HRESOURCE { void *pDrvPrivate; };
struct D3D10_DDI_BOX { LONG left, top, front, right, bottom, back; };
struct pipe_box { int x, y, z, width, height, depth; };
struct pipe_resource { int target, usage; unsigned width0, height0, depth0, array_size, last_level, bind; };
struct pipe_context; struct pipe_screen { pipe_resource *(*resource_create)(pipe_screen *, pipe_resource *); };
struct pipe_context { pipe_screen *screen;
  void (*resource_copy_region)(pipe_context *, pipe_resource *, unsigned, unsigned, unsigned, unsigned,
                               pipe_resource *, unsigned, const pipe_box *); };
struct Device { pipe_context *pipe; }; struct Resource { pipe_resource *resource; };
static Device *CastDevice(D3D10DDI_HDEVICE h) { return (Device *)h.pDrvPrivate; }
static Resource *CastResource(D3D10DDI_HRESOURCE h) { return (Resource *)h.pDrvPrivate; }
static unsigned u_minify(unsigned v, unsigned l) { return v >> l ? v >> l : 1; }
static void u_box_3d(int x, int y, int z, int w, int h, int d, pipe_box *b) { *b = {x, y, z, w, h, d}; }
static void pipe_resource_reference(pipe_resource **p, pipe_resource *v) { *p = v; }
static bool predicate = true; static bool CheckPredicate(Device *) { return predicate; }
static void refuse(D3D10DDI_HDEVICE, const char *, int, UINT) { assert(false); }
enum { E_NOTIMPL = -1 };
struct AgxPlanarCopy { D3D10DDI_HRESOURCE dst, src; UINT x, y; const D3D10_DDI_BOX *box; };
static Resource *planar, planes[2]; /* a planar resource has one resource for each plane */
static bool AgxD3d11PlanarResource(D3D10DDI_HRESOURCE r) { return planar && r.pDrvPrivate == planar; }
static bool AgxD3d11PlanarCopy(UINT p, D3D10DDI_HRESOURCE, UINT x, UINT y, D3D10DDI_HRESOURCE src,
                               const D3D10_DDI_BOX *box, AgxPlanarCopy *out) {
  *out = {{&planes[p]}, src, x, y, box}; return true; }
typedef void (*PFND3D10DDI_RESOURCECOPYREGION)(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, UINT, UINT, UINT,
  D3D10DDI_HRESOURCE, UINT, const D3D10_DDI_BOX *);
BODY
static unsigned base, regions; static pipe_resource temporary, buffer = {PIPE_BUFFER, 0, 256, 1, 1, 1};
static int from, to, bytes;
static void baseCopy(D3D10DDI_HDEVICE, D3D10DDI_HRESOURCE, UINT, UINT, UINT, UINT, D3D10DDI_HRESOURCE, UINT,
                     const D3D10_DDI_BOX *) { ++base; }
int main() {
  pipe_screen screen = {[](pipe_screen *, pipe_resource *t) { temporary = *t; return &temporary; }};
  pipe_context pipe = {&screen, [](pipe_context *, pipe_resource *d, unsigned, unsigned x, unsigned, unsigned,
      pipe_resource *s, unsigned, const pipe_box *b) {
    ++regions; bytes = b->width;
    if (s == &buffer) { assert(d == &temporary); from = b->x; } else { assert(d == &buffer); to = (int)x; } }};
  Device device = {&pipe}; Resource resource = {&buffer};
  D3D10DDI_HDEVICE d = {&device}; D3D10DDI_HRESOURCE r = {&resource};
  D3D10_DDI_BOX box = {0, 0, 0, 64, 1, 1};
  copy_region(d, r, 0, 128, 0, 0, r, 0, &box, baseCopy);   /* the base copy refuses one buffer */
  assert(!base && regions == 2 && from == 0 && to == 128 && bytes == 64);
  copy_region(d, r, 0, 32, 0, 0, r, 0, &box, baseCopy);    /* overlapping, as before */
  assert(!base && regions == 4);
  predicate = false;
  copy_region(d, r, 0, 128, 0, 0, r, 0, &box, baseCopy);
  assert(!base && regions == 4);
  predicate = true;
  copy_region(d, r, 0, 224, 0, 0, r, 0, &box, baseCopy);   /* past the end: the base copy decides */
  assert(base == 1 && regions == 4);
  Resource other = {&buffer}; D3D10DDI_HRESOURCE o = {&other};
  copy_region(d, r, 0, 0, 0, 0, o, 0, &box, baseCopy);
  assert(base == 2 && regions == 4);
  Resource nv12 = {nullptr}; planar = &nv12; D3D10DDI_HRESOURCE n = {&nv12};
  copy_region(d, n, 0, 0, 0, 0, o, 0, &box, baseCopy);     /* both planes */
  assert(base == 4 && regions == 4);
  return 0;
}
'''

# Views of planar textures: the documented formats reach the plane they name,
# every other one is refused with a code a creation may report.
VIEWS = r'''
#include <cassert>
#include <cstring>
typedef long long HRESULT; typedef unsigned UINT;
#define APIENTRY
#define E_NOTIMPL 0x80004001LL
#define E_INVALIDARG 0x80070057LL
#define E_FAIL 0x80004005LL
#define E_OUTOFMEMORY 0x8007000ELL
enum DXGI_FORMAT { DXGI_FORMAT_NV12 = 103, DXGI_FORMAT_P010 = 104, DXGI_FORMAT_R16G16_UNORM = 35, DXGI_FORMAT_R16G16_UINT = 36,
  DXGI_FORMAT_R32_UINT = 42, DXGI_FORMAT_R8G8_UNORM = 49, DXGI_FORMAT_R8G8_UINT = 50, DXGI_FORMAT_R16_UNORM = 56, DXGI_FORMAT_R16_UINT = 57,
  DXGI_FORMAT_R8_UNORM = 61, DXGI_FORMAT_R8_UINT = 62, DXGI_FORMAT_R8G8B8A8_UNORM = 28 };
struct D3D10DDI_HDEVICE { void *pDrvPrivate; };
typedef D3D10DDI_HDEVICE D3D10DDI_HRESOURCE, D3D10DDI_HSHADERRESOURCEVIEW, D3D10DDI_HRTSHADERRESOURCEVIEW,
  D3D10DDI_HRENDERTARGETVIEW, D3D10DDI_HRTRENDERTARGETVIEW, D3D11DDI_HUNORDEREDACCESSVIEW, D3D11DDI_HRTUNORDEREDACCESSVIEW;
enum { D3D10DDIRESOURCE_BUFFER, D3D10DDIRESOURCE_TEXTURE1D, D3D10DDIRESOURCE_TEXTURE2D, D3D10DDIRESOURCE_TEXTURE3D };
struct D3D11DDIARG_CREATEUNORDEREDACCESSVIEW { D3D10DDI_HRESOURCE hDrvResource; DXGI_FORMAT Format; int ResourceDimension; int Buffer, Tex1D, Tex3D;
  struct { UINT MipSlice, FirstArraySlice, ArraySize; } Tex2D; };
struct D3D11DDIARG_CREATESHADERRESOURCEVIEW : D3D11DDIARG_CREATEUNORDEREDACCESSVIEW {};
struct D3D10DDIARG_CREATERENDERTARGETVIEW : D3D11DDIARG_CREATEUNORDEREDACCESSVIEW {};
struct D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW { D3D10DDI_HRESOURCE hDrvResource; DXGI_FORMAT Format; int ResourceDimension; int Buffer, Tex1D, Tex3D;
  struct { UINT MipSlice, FirstArraySlice, ArraySize, PlaneSlice; } Tex2D; };
struct Resource { DXGI_FORMAT Format; };
struct AgxPlanar { Resource outer; struct { unsigned element[2]; } layout; Resource plane[2]; };
static AgxPlanar *planar;
static AgxPlanar *planar_from(D3D10DDI_HRESOURCE r) { return planar && r.pDrvPrivate == planar ? planar : nullptr; }
static D3D10DDI_HRESOURCE plane_handle(AgxPlanar *p, UINT i) { return {&p->plane[i]}; }
static bool AgxD3d10WindowsDiagnosticSwitch(const char *) { return false; }
@RULE@
static HRESULT reported; static int errors, views; static void *seen;
static void refuse_from(const char *origin, D3D10DDI_HDEVICE, const char *, HRESULT hr, UINT, UINT = 0) {
  ++errors; reported = AgxCreateRefusal(origin, hr); }
template <typename A> static void view(D3D10DDI_HDEVICE, const A *a, D3D10DDI_HDEVICE, D3D10DDI_HDEVICE) { ++views; seen = a->hDrvResource.pDrvPrivate; }
static struct { decltype(&view<D3D11DDIARG_CREATESHADERRESOURCEVIEW>) pfnCreateShaderResourceView;
  decltype(&view<D3D10DDIARG_CREATERENDERTARGETVIEW>) pfnCreateRenderTargetView;
  decltype(&view<D3D11DDIARG_CREATEUNORDEREDACCESSVIEW>) pfnCreateUnorderedAccessView; } inner = {view, view, view};
@PLANES@
@ENTRIES@
@SLICE@
@CREATE@
@UAV11@
int main() {
  AgxPlanar wide = {{DXGI_FORMAT_P010}, {{2, 4}}}, narrow = {{DXGI_FORMAT_NV12}, {{1, 2}}};
  const DXGI_FORMAT all[] = {DXGI_FORMAT_R16G16_UNORM, DXGI_FORMAT_R16G16_UINT, DXGI_FORMAT_R32_UINT, DXGI_FORMAT_R8G8_UNORM, DXGI_FORMAT_R8G8_UINT,
    DXGI_FORMAT_R16_UNORM, DXGI_FORMAT_R16_UINT, DXGI_FORMAT_R8_UNORM, DXGI_FORMAT_R8_UINT, DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_NV12, DXGI_FORMAT_P010};
  /* per format: plane + 1 for NV12, for P010, and for P010's unordered access */
  const int want[][3] = {{0, 2, 2}, {0, 2, 2}, {0, 0, 2}, {2, 0, 0}, {2, 0, 0}, {0, 1, 1}, {0, 1, 1}, {1, 0, 0}, {1, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}};
  for (int f = 0; f < 12; ++f) for (int p = 0; p < 2; ++p) for (int kind = 0; kind < 3; ++kind) {
    planar = p ? &wide : &narrow;
    D3D11DDIARG_CREATESHADERRESOURCEVIEW s = {}; D3D10DDIARG_CREATERENDERTARGETVIEW r = {}; D3D11DDIARG_CREATEUNORDEREDACCESSVIEW u = {};
    s.hDrvResource = r.hDrvResource = u.hDrvResource = {planar}; s.Format = r.Format = u.Format = all[f];
    errors = views = 0; reported = 0;
    if (kind == 0) CreateShaderResourceViewPlanar({}, &s, {}, {});
    if (kind == 1) CreateRenderTargetViewPlanar({}, &r, {}, {});
    if (kind == 2) CreateUnorderedAccessViewPlanar({}, &u, {}, {});
    const int plane = want[f][p ? 1 + (kind == 2) : 0];
    assert(plane ? views == 1 && !errors && seen == &planar->plane[plane - 1]
                 : !views && errors == 1 && reported == E_OUTOFMEMORY);
  }
  /* the WDDM 2.0 plane slice: the wrong plane is refused by the creation, and by nothing while a size is asked for */
  planar = &wide;
  D3DWDDM2_0DDIARG_CREATEUNORDEREDACCESSVIEW in = {{planar}, DXGI_FORMAT_R16_UNORM, D3D10DDIRESOURCE_TEXTURE2D};
  D3D11DDIARG_CREATEUNORDEREDACCESSVIEW out = {};
  in.Tex2D.PlaneSlice = 1; errors = 0; reported = 0;
  assert(!uav11(nullptr, {}, &in, &out) && !errors);
  assert(!uav11("CreateUnorderedAccessViewWDDM2_0", {}, &in, &out) && errors == 1 && reported == E_OUTOFMEMORY);
  in.Format = DXGI_FORMAT_R32_UINT;
  assert(uav11("CreateUnorderedAccessViewWDDM2_0", {}, &in, &out) && errors == 1);
  return 0;
}
'''


class LegalCallsKeepDevice(unittest.TestCase):
    def test_refused_creation_reports_an_allowed_code(self):
        run(REFUSAL.replace("BODY", cut(SCRIPT, "static inline HRESULT\nAgxCreateRefusal(",
                                        "static inline void\nAgxSetErrorWithOrigin(")))

    def test_update_box_of_a_small_compressed_level(self):
        update = SCRIPT[SCRIPT.index("'ResourceUpdateSubResourceUP','''"):]
        run(UPDATE.replace("EXTENT", cut(SCRIPT, "static unsigned\nAgxD3d10CopyExtent(", "/* D3D10.1 format"))
            .replace("BODY", cut(update, "/* As in ResourceCopyRegion (C72)", "   } else {")))

    def test_views_of_planar_textures(self):
        run(VIEWS.replace("@RULE@", cut(SCRIPT, "static inline HRESULT\nAgxCreateRefusal(",
                                      "static inline void\nAgxSetErrorWithOrigin("))
            .replace("@PLANES@", cut(PLANAR, "bool\nplanar_view_plane(", "D3D11DDI_DEVICEFUNCS inner;"))
            .replace("@ENTRIES@", cut(PLANAR, "template <typename Args>\nbool\nplanar_view(",
                                    "void APIENTRY\nCheckFormatSupportPlanar("))
            .replace("@SLICE@", cut(PLANAR, "bool\nAgxD3d11PlanarSlice(", "bool\nAgxD3d11PlanarCopy("))
            .replace("@CREATE@", cut(WDDM2, "void\nrefuse_create(", "/* ----- 11.1 constant-buffer"))
            .replace("@UAV11@", cut(WDDM2, "bool\nuav11(", "SIZE_T APIENTRY\nCalcPrivateUnorderedAccessViewSizeWDDM2_0(")))

    def test_copy_inside_one_buffer(self):
        run(COPY.replace("BODY", cut(WDDM2, "bool\nboxes_overlap(", "void APIENTRY\nResourceCopyRegion1(")))


if __name__ == "__main__":
    unittest.main()
