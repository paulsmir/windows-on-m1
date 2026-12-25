"""ResolveSubresource of depth textures, D3D12 and D3D11, with the real code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- D3D12 refused a resolve in a depth format while the list ran, which removes
  the device; D3D11 blitted it with the colour mask, which draws nothing.
- A resolve of depth must average, so it goes through a colour view of the
  plane (a depth pass takes one sample), and never through a depth format.
- Subresource numbers of a D24S8 or D32S8 texture count the stencil as plane 1;
  D3D12 resolves one plane, D3D11 has no planes and resolves both.
- agx_blit traps on a format that the blitter cannot draw or sample: such a
  resolve must be refused before the blit.
"""
import unittest

from test_d3d12_stencil_planes import DDI, WINSYS, build_and_run
from test_d3d12_view_mapping import block
from test_dxbc_to_nir import ROOT

STATE = ROOT / 'drivers/apple-agx/mesa/scripts/build-native-asahi-state.py'

COMMON = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
#include "util/u_math.h"
using UINT = unsigned; using HRESULT = int; using DXGI_FORMAT = unsigned;
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_NOTIMPL (-2)
#define FALSE 0
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
struct Tex { pipe_resource r = {}; Tex *stencil = nullptr; };
static pipe_resource *AgxWin32AsahiStencilPlane(pipe_resource *r) { Tex *t = reinterpret_cast<Tex *>(r); return t->stencil ? &t->stencil->r : nullptr; }
static Tex *make(pipe_format f, unsigned samples, unsigned w = 64, unsigned h = 32, unsigned layers = 1, unsigned levels = 1) {
    Tex *t = new Tex();
    t->r.format = f; t->r.width0 = w; t->r.height0 = h; t->r.depth0 = 1; t->r.array_size = layers; t->r.last_level = levels - 1;
    t->r.nr_samples = t->r.nr_storage_samples = samples; t->r.target = PIPE_TEXTURE_2D;
    if (f == PIPE_FORMAT_Z24_UNORM_S8_UINT || f == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT) t->stencil = make(PIPE_FORMAT_S8_UINT, samples, w, h, layers, levels);
    return t;
}
static std::vector<pipe_blit_info> blits;
static pipe_format unsupported; static unsigned unsupported_bind = PIPE_BIND_RENDER_TARGET;
static void blit(pipe_context *, const pipe_blit_info *b) { blits.push_back(*b); }
static bool supported(pipe_screen *, pipe_format f, pipe_texture_target, unsigned, unsigned, unsigned bind) {
    return (f != unsupported || bind != unsupported_bind) && (bind != PIPE_BIND_RENDER_TARGET || !util_format_is_depth_or_stencil(f)); }
/* the formats of DXGI as the driver's table gives them without a depth binding */
static pipe_format FormatTranslate(DXGI_FORMAT f, int) {
    switch (f) { case 28: return PIPE_FORMAT_R8G8B8A8_UNORM; case 40: return PIPE_FORMAT_Z32_FLOAT; case 41: return PIPE_FORMAT_R32_FLOAT;
    case 45: return PIPE_FORMAT_Z24_UNORM_S8_UINT; case 20: return PIPE_FORMAT_Z32_FLOAT_S8X24_UINT; case 55: return PIPE_FORMAT_Z16_UNORM;
    case 56: return PIPE_FORMAT_R16_UNORM; default: return PIPE_FORMAT_NONE; } }
static bool colour(const pipe_blit_info &b, const Tex *d, const Tex *s, pipe_format f) {
    return b.dst.resource == &d->r && b.src.resource == &s->r && b.dst.format == f && b.src.format == f && b.mask == PIPE_MASK_RGBA &&
           !b.render_condition_enable && b.src.box.depth == 1 && b.dst.box.depth == 1; }
static const struct { unsigned dxgi; pipe_format texture, view; } kDepth[] = {{40, PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_R32_FLOAT},
    {55, PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_R16_UNORM}, {45, PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_R32_FLOAT},
    {20, PIPE_FORMAT_Z32_FLOAT_S8X24_UINT, PIPE_FORMAT_R32_FLOAT}};
'''

D3D12 = COMMON + r'''
struct AGX_D3D12_BUFFER { void *Resource; };
struct AGX_D3D12_OWNER { pipe_context *Context; unsigned PendingCopies; };
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
template <class... T> static void receipt(const char *, HRESULT, T...) {}
/* PRODUCTION */
int main() {
    pipe_screen screen = {}; screen.is_format_supported = supported;
    pipe_context pipe = {}; pipe.screen = &screen; pipe.blit = blit;
    AGX_D3D12_OWNER owner = {&pipe, 0};
    for (const auto &f : kDepth) for (unsigned plane = 0; plane < 2; ++plane) {
        Tex *s = make(f.texture, 4, 64, 32, 3), *d = make(f.texture, 1, 128, 64, 2, 2);
        AGX_D3D12_BUFFER sb = {&s->r}, db = {&d->r};
        blits.clear();
        const HRESULT hr = AgxD3d12OwnerResolve(&owner, &db, 1, 1, plane, &sb, 2, plane, f.dxgi, nullptr);
        if (plane && !s->stencil) { CHECK(hr == E_INVALIDARG && blits.empty()); continue; }
        CHECK(hr == S_OK && blits.size() == 1);
        CHECK(plane ? colour(blits[0], d->stencil, s->stencil, PIPE_FORMAT_R8_UINT) : colour(blits[0], d, s, f.view));
        CHECK(blits[0].dst.level == 1 && blits[0].dst.box.z == 1 && blits[0].src.box.z == 2 && blits[0].dst.box.width == 64 && blits[0].dst.box.height == 32);
        const AGX_D3D12_RESOLVE_REGION part = {5, 6, 7, 8, 9, 10};
        blits.clear(); CHECK(AgxD3d12OwnerResolve(&owner, &db, 0, 0, plane, &sb, 0, plane, f.dxgi, &part) == S_OK && blits.size() == 1);
        CHECK(blits[0].dst.box.x == 5 && blits[0].dst.box.y == 6 && blits[0].src.box.x == 7 && blits[0].src.box.y == 8 && blits[0].src.box.width == 9 && blits[0].src.box.height == 10);
        blits.clear(); CHECK(AgxD3d12OwnerResolve(&owner, &db, 2, 0, plane, &sb, 0, plane, f.dxgi, nullptr) == E_INVALIDARG);
        CHECK(AgxD3d12OwnerResolve(&owner, &db, 1, 2, plane, &sb, 0, plane, f.dxgi, nullptr) == E_INVALIDARG);
        CHECK(AgxD3d12OwnerResolve(&owner, &db, 1, 0, plane, &sb, 3, plane, f.dxgi, nullptr) == E_INVALIDARG);
        if (s->stencil) CHECK(AgxD3d12OwnerResolve(&owner, &db, 1, 0, 1 - plane, &sb, 0, plane, f.dxgi, nullptr) == E_INVALIDARG);
        CHECK(AgxD3d12OwnerResolve(&owner, &db, 2, 0, plane, &sb, 0, plane, f.dxgi, &part) == E_INVALIDARG); /* past the last mip */
        CHECK(blits.empty());
    }
    /* depth into a colour texture of the same element, not of another one, nor from D24 (its floats are not its bits) */
    Tex *z = make(PIPE_FORMAT_Z32_FLOAT, 2), *z24 = make(PIPE_FORMAT_Z24_UNORM_S8_UINT, 2), *r32 = make(PIPE_FORMAT_R32_FLOAT, 1), *r16 = make(PIPE_FORMAT_R16_UNORM, 1);
    AGX_D3D12_BUFFER zb = {&z->r}, z24b = {&z24->r}, r32b = {&r32->r}, r16b = {&r16->r};
    CHECK(AgxD3d12OwnerResolve(&owner, &r32b, 0, 0, 0, &zb, 0, 0, 41, nullptr) == S_OK && blits.size() == 1 && colour(blits[0], r32, z, PIPE_FORMAT_R32_FLOAT));
    CHECK(AgxD3d12OwnerResolve(&owner, &r16b, 0, 0, 0, &zb, 0, 0, 40, nullptr) == E_INVALIDARG);
    CHECK(AgxD3d12OwnerResolve(&owner, &r32b, 0, 0, 0, &z24b, 0, 0, 45, nullptr) == E_INVALIDARG && blits.size() == 1);
    /* colours as before: their own format, no planes, and no blit that would trap */
    Tex *c = make(PIPE_FORMAT_R8G8B8A8_UNORM, 4), *one = make(PIPE_FORMAT_R8G8B8A8_UNORM, 1);
    AGX_D3D12_BUFFER cb = {&c->r}, ob = {&one->r};
    CHECK(AgxD3d12OwnerResolve(&owner, &ob, 0, 0, 0, &cb, 0, 0, 28, nullptr) == S_OK && blits.size() == 2 && colour(blits[1], one, c, PIPE_FORMAT_R8G8B8A8_UNORM));
    CHECK(AgxD3d12OwnerResolve(&owner, &ob, 0, 0, 0, &cb, 0, 1, 28, nullptr) == E_INVALIDARG && AgxD3d12OwnerResolve(&owner, &ob, 0, 0, 1, &cb, 0, 0, 28, nullptr) == E_INVALIDARG);
    CHECK(AgxD3d12OwnerResolve(&owner, &ob, 0, 0, 0, &ob, 0, 0, 28, nullptr) == E_INVALIDARG);
    unsupported = PIPE_FORMAT_R8G8B8A8_UNORM;
    for (unsigned bind : {PIPE_BIND_RENDER_TARGET, PIPE_BIND_SAMPLER_VIEW}) { unsupported_bind = bind;
        CHECK(AgxD3d12OwnerResolve(&owner, &ob, 0, 0, 0, &cb, 0, 0, 28, nullptr) == E_NOTIMPL && blits.size() == 2); }
    puts("PASS");
}
'''

D3D11 = COMMON + r'''
typedef void VOID;
struct D3D10DDI_HDEVICE { void *p; }; struct D3D10DDI_HRESOURCE { void *p; };
struct Device { pipe_context *pipe; }; struct Resource { pipe_resource *resource; Device *owner_device; UINT MipLevels, NumSubResources; };
static Device *CastDevice(D3D10DDI_HDEVICE h) { return static_cast<Device *>(h.p); }
static Resource *CastResource(D3D10DDI_HRESOURCE h) { return static_cast<Resource *>(h.p); }
static HRESULT error; static bool predicate = true;
static void SetError(D3D10DDI_HDEVICE, HRESULT hr) { error = hr; }
static bool CheckPredicate(Device *) { return predicate; }
static void Resolve(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDstResource, UINT DstSubResource, D3D10DDI_HRESOURCE hSrcResource, UINT SrcSubResource, DXGI_FORMAT ResolveFormat) {
/* PRODUCTION */
}
int main() {
    pipe_screen screen = {}; screen.is_format_supported = supported;
    pipe_context pipe = {}; pipe.screen = &screen; pipe.blit = blit;
    Device device = {&pipe}; const D3D10DDI_HDEVICE h = {&device};
    const auto run = [&](Tex *d, UINT dsub, Tex *s, UINT ssub, DXGI_FORMAT f) {
        Resource ds = {&d->r, &device, d->r.last_level + 1u, (d->r.last_level + 1u) * d->r.array_size}, ss = {&s->r, &device, 1, s->r.array_size};
        blits.clear(); error = S_OK; Resolve(h, {&ds}, dsub, {&ss}, ssub, f); return error; };
    for (const auto &f : kDepth) {
        Tex *s = make(f.texture, 4, 64, 32, 3), *d = make(f.texture, 1, 128, 64, 2, 2);
        CHECK(run(d, 3, s, 2, f.dxgi) == S_OK && blits.size() == (s->stencil ? 2u : 1u) && colour(blits[0], d, s, f.view));
        if (s->stencil) CHECK(colour(blits[1], d->stencil, s->stencil, PIPE_FORMAT_R8_UINT));
        for (const auto &b : blits) CHECK(b.dst.level == 1 && b.dst.box.z == 1 && b.src.box.z == 2 && b.dst.box.width == 64 && b.src.box.height == 32);
        CHECK(run(d, 0, s, 0, f.dxgi) == E_INVALIDARG && blits.empty()); /* other extent */
    }
    /* the pair games use: a depth buffer resolved into a colour texture as R32_FLOAT */
    Tex *z = make(PIPE_FORMAT_Z32_FLOAT, 2), *r32 = make(PIPE_FORMAT_R32_FLOAT, 1), *r16 = make(PIPE_FORMAT_R16_UNORM, 1), *z16 = make(PIPE_FORMAT_Z16_UNORM, 1);
    CHECK(run(r32, 0, z, 0, 41) == S_OK && blits.size() == 1 && colour(blits[0], r32, z, PIPE_FORMAT_R32_FLOAT));
    CHECK(run(r16, 0, z, 0, 40) == E_INVALIDARG && run(z16, 0, z, 0, 40) == E_INVALIDARG && blits.empty());
    Tex *c = make(PIPE_FORMAT_R8G8B8A8_UNORM, 4), *one = make(PIPE_FORMAT_R8G8B8A8_UNORM, 1);
    CHECK(run(one, 0, c, 0, 28) == S_OK && blits.size() == 1 && colour(blits[0], one, c, PIPE_FORMAT_R8G8B8A8_UNORM));
    CHECK(run(one, 0, c, 0, 1) == E_INVALIDARG && blits.empty());
    unsupported = PIPE_FORMAT_R8G8B8A8_UNORM;
    for (unsigned bind : {PIPE_BIND_RENDER_TARGET, PIPE_BIND_SAMPLER_VIEW}) { unsupported_bind = bind; CHECK(run(one, 0, c, 0, 28) == E_NOTIMPL && blits.empty()); }
    unsupported = PIPE_FORMAT_NONE;
    predicate = false; CHECK(run(one, 0, c, 0, 28) == S_OK && blits.empty());
    puts("PASS");
}
'''


class ResolvePlanes(unittest.TestCase):
    def test_d3d12_owner(self):
        owner, header = (WINSYS / 'agx_d3d12_windows.cpp').read_text(), (WINSYS / 'agx_d3d12_windows.h').read_text()
        end = header.index('} AGX_D3D12_RESOLVE_REGION;')
        code = header[header.rindex('typedef struct {', 0, end):end] + '} AGX_D3D12_RESOLVE_REGION;\n'
        code += '\n'.join(block(owner, m) + (';' if m.startswith('struct') else '') for m in (
            'static unsigned block_bytes(', 'static unsigned level_extent(unsigned extent, unsigned level) {',
            'static bool combined_depth_stencil(', 'static bool depth_texture(', 'struct COPY_PLANE {', 'static bool copy_plane(',
            'static bool resolve_region_valid(', 'extern "C" HRESULT AgxD3d12OwnerResolve('))
        replay = ' '.join(DDI.read_text().split())  # the recorded planes reach the owner in their places
        self.assertIn('AgxD3d12OwnerResolve(owner, &dst, r.dst_level, r.dst_layer, r.dst_plane, &src, r.src_layer, r.src_plane,', replay)
        build_and_run(self, D3D12.replace('/* PRODUCTION */', code))

    def test_d3d11_frontend(self):
        text = STATE.read_text()
        marker = "'ResourceResolveSubResource','''"
        start = text.index(marker) + len(marker)
        build_and_run(self, D3D11.replace('/* PRODUCTION */', text[start:text.index("''')", start)]))


if __name__ == '__main__':
    unittest.main()
