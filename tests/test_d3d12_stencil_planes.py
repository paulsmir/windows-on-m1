"""Depth and stencil of a combined texture as D3D12 planes, with the real
recording and owner code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- D3D12 numbers subresources mip + slice * mips + plane * mips * slices
  (D3D12CalcSubresource). The driver took plane 1 for slices past the end:
  every copy of a stencil plane was refused and removed the device.
- A depth plane was copied as the packed pair: of D24S8 the stencil reached
  the buffer in bits 24..31 (the driver must write zeros there, DirectX-Specs
  PlanarDepthStencilDDISpec) and an upload of the depth overwrote the stencil;
  of D32S8X24 (4 byte footprint, 8 byte pair) it was refused. A copy between
  two textures moved both planes.
- D24 values must come back bit for bit: they are floats in the texture.
- D32 and D16 without stencil go the same way (EXP3297 VP16E/VP16D: their
  staging texture had the depth format, and the hardware stored it tiled).
"""
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_dxbc_to_nir import ROOT, host_flags, local_tree
from test_d3d12_view_mapping import block

DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'

RECORD = r'''
template <class T> auto plane_of(const T &c, int) -> decltype(c.plane) { return c.plane; }
template <class T> UINT plane_of(const T &, long) { return 0; }
template <class T> auto planes_of(const T &c, int) -> decltype(c.dst_plane) { return c.planar ? c.dst_plane | c.src_plane << 4 : 0x1000u; }
template <class T> UINT planes_of(const T &, long) { return 0x9999; }
#define CHECK(x) do { if (!(x)) { printf("line %d: %s; format %u plane %u slice %u mip %u error %d\n", __LINE__, #x, format, plane, slice, mip, l.error); return 1; } } while (0)
int main() {
    AgxD3d12Heap th = {reinterpret_cast<void *>(1), 0x100000, 1 << 20}, bh = {reinterpret_cast<void *>(2), 0x900000, 1 << 20};
    AgxD3d12Resource b = {&bh, 0x900000, 1 << 20, D3D12DDI_RT_BUFFER, 0, 1 << 20, 1, 1, 1};
    AgxD3d12CommandList l = {};
    D3D12DDI_HCOMMANDLIST h = {&l};
    const D3D12DDIARG_PLACED_RESOURCE tl = {D3D12DDI_RL_SELECT_SUBRESOURCE, nullptr};
    const UINT formats[] = {DXGI_FORMAT_R24G8_TYPELESS, DXGI_FORMAT_D24_UNORM_S8_UINT, DXGI_FORMAT_R32G8X24_TYPELESS, DXGI_FORMAT_D32_FLOAT_S8X24_UINT};
    enum { LAYERS = 3, LEVELS = 4, W = 40, H = 24 };
    for (UINT format : formats)
        for (UINT plane = 0; plane < 2; ++plane)
            for (UINT slice = 0; slice < LAYERS; ++slice)
                for (UINT mip = 0; mip < LEVELS; ++mip) {
                    AgxD3d12Resource t = {&th, 0x100000, 1 << 20, D3D12DDI_RT_TEXTURE2D, format, W, H, LAYERS, LEVELS}, t2 = t;
                    D3D12DDIARG_BUFFER_PLACEMENT tex = {}, buf = {}, tex2 = {};
                    tex.BaseAddress.UMD.hResource.pDrvPrivate = &t;
                    tex.BaseAddress.UMD.Offset = mip + slice * LEVELS + plane * LEVELS * LAYERS;
                    tex2.BaseAddress.UMD.hResource.pDrvPrivate = &t2;
                    tex2.BaseAddress.UMD.Offset = mip + ((slice + 1) % LAYERS) * LEVELS + plane * LEVELS * LAYERS;
                    buf.BaseAddress.UMD.hResource.pDrvPrivate = &b;
                    buf.BaseAddress.UMD.Offset = 1024;
                    const UINT w = W >> mip, hh = H >> mip, bytes = plane ? 1 : 4;
                    D3D12DDIARG_PHYSICAL_SUBRESOURCE_PITCHED_LAYOUT fp = {plane ? 60u : 39u, w, hh, 1, 256, 256 * hh};
                    const D3D12DDIARG_PLACED_RESOURCE bl = {D3D12DDI_RL_PLACED_PHYSICAL_SUBRESOURCE_PITCHED, &fp};
                    for (UINT out = 0; out < 2; ++out) {
                        l = {};
                        if (out) CopyTextureRegion(h, &buf, bl, 0, 0, 0, &tex, tl, nullptr);
                        else CopyTextureRegion(h, &tex, tl, 0, 0, 0, &buf, bl, nullptr);
                        CHECK(!l.error && l.commands == 1 && l.recorded.kind == kCommandTextureCopy);
                        const AgxD3d12TextureCopy &c = l.recorded.texture_copy;
                        CHECK(c.level == mip && c.layer == slice && plane_of(c, 0) == plane && UINT(c.to_buffer) == out);
                        CHECK(!c.x && !c.y && c.width == w && c.height == hh && c.depth == 1 && c.offset == 1024 && c.pitch == 256);
                    }
                    if (mip == 0) { /* offsets count the plane's own elements */
                        const D3D12DDI_BOX box = {4, 2, 0, 10, 6, 1};
                        l = {}; CopyTextureRegion(h, &tex, tl, 1, 3, 0, &buf, bl, &box);
                        const AgxD3d12TextureCopy &in = l.recorded.texture_copy;
                        CHECK(!l.error && in.x == 1 && in.y == 3 && in.width == 6 && in.height == 4 && in.offset == 1024 + 2 * 256 + 4 * bytes);
                        l = {}; CopyTextureRegion(h, &buf, bl, 1, 3, 0, &tex, tl, &box);
                        CHECK(!l.error && in.x == 4 && in.y == 2 && in.offset == 1024 + 3 * 256 + bytes);
                    }
                    l = {}; CopyTextureRegion(h, &tex2, tl, 0, 0, 0, &tex, tl, nullptr);
                    CHECK(!l.error && l.commands == 1 && l.recorded.kind == kCommandTextureRegionCopy);
                    const AgxD3d12TextureRegionCopy &r = l.recorded.region_copy;
                    CHECK(planes_of(r, 0) == (plane | plane << 4) && r.src_level == mip && r.dst_level == mip && r.src_layer == slice &&
                          r.dst_layer == (slice + 1) % LAYERS && r.width == w && r.height == hh && r.layers == 1 && !r.whole_levels);
                    /* refused: past the last plane, the other plane's element, the pair as an element, a second Z */
                    tex.BaseAddress.UMD.Offset = 2 * LEVELS * LAYERS;
                    l = {}; CopyTextureRegion(h, &buf, bl, 0, 0, 0, &tex, tl, nullptr); CHECK(l.error && !l.commands);
                    l = {}; CopyTextureRegion(h, &tex2, tl, 0, 0, 0, &tex, tl, nullptr); CHECK(l.error && !l.commands);
                    tex.BaseAddress.UMD.Offset = mip + slice * LEVELS + plane * LEVELS * LAYERS;
                    fp.Format = plane ? 39u : 60u;
                    l = {}; CopyTextureRegion(h, &buf, bl, 0, 0, 0, &tex, tl, nullptr); CHECK(l.error && !l.commands);
                    fp.Format = plane ? format : 60u;
                    l = {}; CopyTextureRegion(h, &tex, tl, 0, 0, 0, &buf, bl, nullptr); CHECK(l.error && !l.commands);
                    const D3D12DDI_BOX deep = {0, 0, 0, 1, 1, 2};
                    l = {}; CopyTextureRegion(h, &tex2, tl, 0, 0, 0, &tex, tl, &deep); CHECK(l.error && !l.commands);
                }
    /* one plane: slices as before, nothing past them */
    const UINT format = 42, plane = 0;
    AgxD3d12Resource t = {&th, 0x100000, 1 << 20, D3D12DDI_RT_TEXTURE2D, format, W, H, LAYERS, LEVELS};
    D3D12DDIARG_BUFFER_PLACEMENT tex = {}, tex2 = {};
    tex.BaseAddress.UMD.hResource.pDrvPrivate = tex2.BaseAddress.UMD.hResource.pDrvPrivate = &t;
    for (UINT sub = 0; sub <= LEVELS * LAYERS; ++sub) {
        const UINT slice = sub / LEVELS, mip = sub % LEVELS;
        tex.BaseAddress.UMD.Offset = sub;
        l = {}; CopyTextureRegion(h, &tex2, tl, 0, 0, 0, &tex, tl, nullptr);
        if (sub == LEVELS * LAYERS) { CHECK(l.error && !l.commands); break; }
        CHECK(!l.error && l.recorded.region_copy.src_level == mip && l.recorded.region_copy.src_layer == slice && planes_of(l.recorded.region_copy, 0) >= 0x1000u);
    }
    puts("PASS");
}
'''

OWNER = r'''
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
using UINT = unsigned; using HRESULT = int;
#define S_OK 0
#define S_FALSE 1
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define DXGI_ERROR_DEVICE_HUNG (-3)
#define SUCCEEDED(x) ((x) >= 0)
#define FAILED(x) ((x) < 0)
#define owner_watch_resource(...) ((void)0)
struct AGX_D3D12_BUFFER { void *Resource; unsigned long long GpuVa, Bytes; void *Cpu; };
struct AGX_D3D12_OWNER { pipe_context *Context; pipe_screen *Screen; unsigned PendingCopies; pipe_resource *UploadStaging, *DownloadStaging; };
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
static void AgxD3d12OwnerRecordError(AGX_D3D12_OWNER *, HRESULT) {}
static int AgxWin32TileCachedEnabled(void) { return 0; }
template <class... T> static void receipt(const char *, HRESULT, T...) {}
/* HEADER */
static bool reserved_texture(pipe_resource *) { return false; }
static bool compressed_texture(AGX_D3D12_OWNER *, pipe_resource *) { return false; }
static HRESULT copy_reserved_texture(AGX_D3D12_OWNER *, const AGX_D3D12_TEXTURE_COPY *) { return E_INVALIDARG; }
static bool staged_upload_discard(unsigned long long) { return true; }
static HRESULT level_upload(AGX_D3D12_OWNER *, const AGX_D3D12_TEXTURE_COPY *, pipe_resource *, pipe_resource *, const pipe_box &, const pipe_box &) { return S_FALSE; }

/* Asahi's storage of a combined texture: a float a texel, and a byte a texel in a resource of its own. A map of the
 * combined resource gives the packed pairs (u_transfer_helper.c); a blit reads or writes the storage in a view format. */
struct Store { pipe_resource r = {}; unsigned bytes = 0; std::vector<unsigned char> level[4][3]; Store *stencil = nullptr; };
static Store *store(pipe_resource *r) { return reinterpret_cast<Store *>(r); }
static pipe_resource *AgxWin32AsahiStencilPlane(pipe_resource *r) { return store(r)->stencil ? &store(r)->stencil->r : nullptr; }
static void AgxWin32AsahiResourceRelease(pipe_resource **r) { delete store(*r); *r = nullptr; }
static unsigned extent(unsigned v, unsigned l) { return v >> l ? v >> l : 1u; }
static bool combined(pipe_format f) { return f == PIPE_FORMAT_Z24_UNORM_S8_UINT || f == PIPE_FORMAT_Z32_FLOAT_S8X24_UINT; }
static Store *make(pipe_format f, unsigned w, unsigned h, unsigned layers, unsigned levels, unsigned seed) {
    Store *s = new Store();
    s->r.format = f; s->r.width0 = w; s->r.height0 = h; s->r.depth0 = 1; s->r.array_size = layers; s->r.last_level = levels - 1;
    s->r.target = f == PIPE_FORMAT_NONE ? PIPE_BUFFER : layers > 1 ? PIPE_TEXTURE_2D_ARRAY : PIPE_TEXTURE_2D;
    s->bytes = f == PIPE_FORMAT_NONE ? 1 : combined(f) ? 4 : util_format_description(f)->block.bits / 8;
    for (unsigned l = 0; l < levels; ++l)
        for (unsigned z = 0; z < layers; ++z) {
            s->level[l][z].resize(size_t(extent(w, l)) * extent(h, l) * s->bytes);
            for (size_t i = 0; i < s->level[l][z].size(); ++i) s->level[l][z][i] = (unsigned char)(i * 13 + z * 50 + l * 90 + seed);
        }
    if (combined(f)) {
        s->stencil = make(PIPE_FORMAT_S8_UINT, w, h, layers, levels, seed + 7);
        for (unsigned l = 0; l < levels; ++l)
            for (unsigned z = 0; z < layers; ++z)
                for (unsigned i = 0; i < extent(w, l) * extent(h, l); ++i)
                    reinterpret_cast<float *>(s->level[l][z].data())[i] = float(((i * 4099u + z * 70001u + l * 900001u + seed * 131u) & 0xffffff) / 16777215.0);
    }
    return s;
}
static pipe_resource *create(pipe_screen *, const pipe_resource *t) { return &make(t->format, t->width0, t->height0, 1, 1, 200)->r; }
struct Map { pipe_transfer t; Store *s; std::vector<unsigned char> pairs; };
static unsigned pair_maps;
static unsigned char *texel(Store *s, unsigned l, unsigned z, unsigned x, unsigned y) { return s->level[l][z].data() + (size_t(y) * extent(s->r.width0, l) + x) * s->bytes; }
static void *map(pipe_context *, pipe_resource *r, unsigned level, unsigned usage, const pipe_box *box, pipe_transfer **out) {
    Map *m = new Map{}; m->s = store(r); m->t.level = level; m->t.usage = (pipe_map_flags)usage; m->t.box = *box; *out = &m->t;
    if (!combined(r->format)) {
        m->t.stride = extent(r->width0, level) * m->s->bytes;
        /* Mesa maps a tiled texture through a copy that starts from zero: an upload must write its whole box */
        if (r->format != PIPE_FORMAT_NONE && (usage & PIPE_MAP_WRITE) && !(usage & PIPE_MAP_READ))
            for (int y = 0; y < box->height; ++y) memset(texel(m->s, level, box->z, box->x, box->y + y), 0, size_t(box->width) * m->s->bytes);
        return texel(m->s, level, box->z, box->x, box->y);
    }
    ++pair_maps;
    const unsigned pair = r->format == PIPE_FORMAT_Z24_UNORM_S8_UINT ? 4 : 8;
    m->t.stride = box->width * pair;
    m->pairs.resize(size_t(m->t.stride) * box->height);
    for (int y = 0; y < box->height; ++y)
        for (int x = 0; x < box->width; ++x) {
            float z; memcpy(&z, texel(m->s, level, box->z, box->x + x, box->y + y), 4);
            const unsigned s8 = *texel(m->s->stencil, level, box->z, box->x + x, box->y + y), z24 = unsigned(double(z) * 0xffffff + .5) | s8 << 24;
            unsigned char *p = m->pairs.data() + y * m->t.stride + x * pair;
            if (pair == 4) memcpy(p, &z24, 4);
            else { memcpy(p, &z, 4); p[4] = (unsigned char)s8; }
        }
    return m->pairs.data();
}
static void unmap(pipe_context *, pipe_transfer *t) {
    Map *m = reinterpret_cast<Map *>(t);
    if (combined(m->s->r.format) && (t->usage & PIPE_MAP_WRITE))
        for (int y = 0; y < t->box.height; ++y)
            for (int x = 0; x < t->box.width; ++x) {
                const unsigned pair = t->stride / t->box.width;
                const unsigned char *p = m->pairs.data() + y * t->stride + x * pair;
                unsigned v; memcpy(&v, p, 4);
                float z; if (pair == 4) z = float((v & 0xffffff) / 16777215.0); else memcpy(&z, p, 4);
                memcpy(texel(m->s, t->level, t->box.z, t->box.x + x, t->box.y + y), &z, 4);
                *texel(m->s->stencil, t->level, t->box.z, t->box.x + x, t->box.y + y) = p[pair == 4 ? 3 : 4];
            }
    delete m;
}
static void copy_store(Store *d, const pipe_blit_info *b, Store *s) {
    assert(d->bytes == s->bytes && b->src.box.width == b->dst.box.width && b->src.box.height == b->dst.box.height && b->src.box.depth == 1 && b->dst.box.depth == 1);
    assert(unsigned(b->dst.box.x + b->dst.box.width) <= extent(d->r.width0, b->dst.level) && unsigned(b->src.box.x + b->src.box.width) <= extent(s->r.width0, b->src.level));
    assert(unsigned(b->dst.box.y + b->dst.box.height) <= extent(d->r.height0, b->dst.level) && unsigned(b->src.box.y + b->src.box.height) <= extent(s->r.height0, b->src.level));
    for (int y = 0; y < b->src.box.height; ++y)
        memcpy(texel(d, b->dst.level, b->dst.box.z, b->dst.box.x, b->dst.box.y + y), texel(s, b->src.level, b->src.box.z, b->src.box.x, b->src.box.y + y), size_t(b->src.box.width) * s->bytes);
}
static unsigned draws;
static void blit(pipe_context *, const pipe_blit_info *b) {
    Store *d = store(b->dst.resource), *s = store(b->src.resource);
    assert(b->src.format == b->dst.format && b->filter == PIPE_TEX_FILTER_NEAREST);
    if (combined(b->src.format)) { /* u_blitter, one aspect */
        assert(b->mask == PIPE_MASK_Z || b->mask == PIPE_MASK_S);
        ++draws;
        if (b->mask == PIPE_MASK_Z) copy_store(d, b, s); else copy_store(d->stencil, b, s->stencil);
        return;
    }
    /* the compute blit: the whole colour mask, and a view of the storage's own element size */
    assert(b->mask == PIPE_MASK_RGBA && d->r.nr_samples <= 1 && s->r.nr_samples <= 1);
    assert((b->src.format == PIPE_FORMAT_R32_FLOAT && s->bytes == 4 && d->bytes == 4) || (b->src.format == PIPE_FORMAT_R8_UINT && s->bytes == 1 && d->bytes == 1) ||
           (b->src.format == PIPE_FORMAT_R16_UNORM && s->bytes == 2 && d->bytes == 2));
    copy_store(d, b, s);
}
static void region(pipe_context *, pipe_resource *, unsigned, unsigned, unsigned, unsigned, pipe_resource *, unsigned, const pipe_box *) { assert(!"both planes"); }
/* PRODUCTION */
template <class T> auto set_plane(T &c, unsigned p, int) -> decltype(c.Plane = p, true) { c.Plane = p; return true; }
template <class T> bool set_plane(T &, unsigned p, long) { return !p; }
#define CHECK(x) do { if (!(x)) { printf("line %d: %s; format %u plane %u slice %u mip %u\n", __LINE__, #x, format, plane, slice, mip); return 1; } } while (0)
static unsigned value(Store *s, unsigned plane, unsigned l, unsigned z, unsigned x, unsigned y) { /* a texel as its buffer holds it */
    if (plane) return *texel(s->stencil, l, z, x, y);
    float f; memcpy(&f, texel(s, l, z, x, y), 4);
    unsigned v; memcpy(&v, &f, 4);
    return s->r.format == PIPE_FORMAT_Z24_UNORM_S8_UINT ? unsigned(double(f) * 16777215.0 + .5) : v;
}
int main() {
    pipe_screen screen = {}; screen.resource_create = create;
    pipe_context pipe = {}; pipe.screen = &screen;
    pipe.texture_map = map; pipe.texture_unmap = unmap; pipe.buffer_map = map; pipe.buffer_unmap = unmap; pipe.blit = blit; pipe.resource_copy_region = region;
    AGX_D3D12_OWNER owner = {&pipe, &screen};
    enum { W = 40, H = 24, LAYERS = 2, LEVELS = 3, PITCH = 256, AT = 512 };
    for (unsigned format : {unsigned(PIPE_FORMAT_Z24_UNORM_S8_UINT), unsigned(PIPE_FORMAT_Z32_FLOAT_S8X24_UINT)})
        for (unsigned plane = 0; plane < 2; ++plane)
            for (unsigned slice = 0; slice < LAYERS; ++slice)
                for (unsigned mip = 0; mip < LEVELS; ++mip)
                    for (unsigned part = 0; part < 2; ++part) {
                        Store *t = make(pipe_format(format), W, H, LAYERS, LEVELS, 1), *same = make(pipe_format(format), W, H, LAYERS, LEVELS, 1);
                        Store *buffer = make(PIPE_FORMAT_NONE, 16384, 1, 1, 1, 3);
                        AGX_D3D12_BUFFER tex = {&t->r}, buf = {&buffer->r, 0, 16384};
                        AGX_D3D12_TEXTURE_COPY c = {};
                        const unsigned lw = W >> mip, lh = H >> mip, x0 = part ? 3 : 0, y0 = part ? 1 : 0, w = part ? 5 : lw, h = part ? 4 : lh, n = plane ? 1 : 4;
                        c.Texture = &tex; c.Buffer = &buf; c.Level = mip; c.Layer = slice; c.X = x0; c.Y = y0; c.Width = w; c.Height = h; c.Depth = 1;
                        c.Offset = AT; c.Pitch = PITCH; c.SlicePitch = PITCH * h; c.ToBuffer = 1;
                        CHECK(set_plane(c, plane, 0));
                        std::vector<unsigned char> before = buffer->level[0][0];
                        CHECK(AgxD3d12OwnerCopyTexture(&owner, &c) == S_OK);
                        for (unsigned i = 0; i < 16384; ++i) {
                            const unsigned at = i - AT, y = at / PITCH, x = at % PITCH / n;
                            unsigned want = before[i];
                            if (i >= AT && y < h && x < w) want = value(t, plane, mip, slice, x0 + x, y0 + y) >> at % n * 8 & 255;
                            CHECK(buffer->level[0][0][i] == want);
                        }
                        /* and back, other values, garbage in the unused bits of D24: only this plane, this subresource, this box */
                        for (unsigned y = 0; y < h; ++y)
                            for (unsigned x = 0; x < w; ++x) {
                                const unsigned v = plane ? x * 9 + y * 31 + 5 : format == PIPE_FORMAT_Z24_UNORM_S8_UINT ? (x * 77773 + y * 999983 + 1) | 0xa5000000u : 0x3e000000u + x * 65537 + y * 4099;
                                memcpy(buffer->level[0][0].data() + AT + y * PITCH + x * n, &v, n);
                            }
                        c.ToBuffer = 0;
                        CHECK(AgxD3d12OwnerCopyTexture(&owner, &c) == S_OK);
                        for (unsigned p = 0; p < 2; ++p) for (unsigned z = 0; z < LAYERS; ++z) for (unsigned l = 0; l < LEVELS; ++l)
                            for (unsigned y = 0; y < unsigned(H >> l); ++y) for (unsigned x = 0; x < unsigned(W >> l); ++x) {
                                unsigned want = value(same, p, l, z, x, y);
                                if (p == plane && z == slice && l == mip && x >= x0 && x < x0 + w && y >= y0 && y < y0 + h) {
                                    want = 0; memcpy(&want, buffer->level[0][0].data() + AT + (y - y0) * PITCH + (x - x0) * n, n);
                                    if (!p && format == PIPE_FORMAT_Z24_UNORM_S8_UINT) want &= 0xffffff;
                                }
                                CHECK(value(t, p, l, z, x, y) == want);
                            }
                        CHECK(!pair_maps);
                        /* bounds, depth, plane number and a too short pitch are refused */
                        AGX_D3D12_TEXTURE_COPY bad = c; bad.Layer = LAYERS; CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
                        bad = c; bad.X = lw - w + 1; CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
                        bad = c; bad.Depth = 2; CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
                        bad = c; bad.Pitch = w * n - 1; CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
                        bad = c; set_plane(bad, 2, 0); CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
#ifdef HAVE_PLANES
                        for (unsigned samples = 1; samples <= 4; samples += 3) { /* texture to texture; samples by drawing */
                            Store *a = make(pipe_format(format), W, H, LAYERS, LEVELS, 1), *d = make(pipe_format(format), W, H, LAYERS, LEVELS, 90), *old = make(pipe_format(format), W, H, LAYERS, LEVELS, 90);
                            a->r.nr_samples = d->r.nr_samples = samples;
                            AGX_D3D12_BUFFER ab = {&a->r}, db = {&d->r};
                            const AGX_D3D12_PLANE_POINT to = {&db, mip, 1 - slice, x0, y0, plane}, from = {&ab, mip, slice, 0, 0, plane};
                            const unsigned drawn = draws;
                            CHECK(AgxD3d12OwnerCopyPlane(&owner, &to, &from, w, h) == S_OK && draws - drawn == (samples > 1));
                            for (unsigned p = 0; p < 2; ++p) for (unsigned z = 0; z < LAYERS; ++z) for (unsigned l = 0; l < LEVELS; ++l)
                                for (unsigned y = 0; y < unsigned(H >> l); ++y) for (unsigned x = 0; x < unsigned(W >> l); ++x) {
                                    const bool in = p == plane && z == 1 - slice && l == mip && x >= x0 && x < x0 + w && y >= y0 && y < y0 + h;
                                    CHECK(value(d, p, l, z, x, y) == (in ? value(a, p, mip, slice, x - x0, y - y0) : value(old, p, l, z, x, y)));
                                }
                            AGX_D3D12_PLANE_POINT wrong = to;
                            wrong.Plane = 1 - plane; CHECK(AgxD3d12OwnerCopyPlane(&owner, &wrong, &from, w, h) == E_INVALIDARG);
                            wrong = to; wrong.Layer = LAYERS; CHECK(AgxD3d12OwnerCopyPlane(&owner, &wrong, &from, w, h) == E_INVALIDARG);
                            wrong = to; wrong.Level = LEVELS; CHECK(AgxD3d12OwnerCopyPlane(&owner, &wrong, &from, w, h) == E_INVALIDARG);
                            wrong = to; wrong.X = lw - w + 1; CHECK(AgxD3d12OwnerCopyPlane(&owner, &wrong, &from, w, h) == E_INVALIDARG);
                            if (samples == 1) { /* a colour texture of the same element; not from D24, whose floats are not its bits */
                                Store *color = make(plane ? PIPE_FORMAT_R8_UNORM : PIPE_FORMAT_R32_UINT, W, H, LAYERS, LEVELS, 90);
                                AGX_D3D12_BUFFER cb = {&color->r};
                                const AGX_D3D12_PLANE_POINT other = {&cb, mip, slice, 0, 0, 0};
                                const HRESULT hr = AgxD3d12OwnerCopyPlane(&owner, &other, &from, w, h);
                                CHECK(hr == (!plane && format == PIPE_FORMAT_Z24_UNORM_S8_UINT ? E_INVALIDARG : S_OK));
                                for (unsigned y = 0; hr == S_OK && y < h; ++y) for (unsigned x = 0; x < w; ++x)
                                    CHECK(!memcmp(texel(color, mip, slice, x, y), texel(plane ? a->stencil : a, mip, slice, x, y), n));
                            }
                        }
#endif
                    }
#ifdef HAVE_PLANES
    /* every D24 value */
    std::vector<uint32_t> in(4096), out(4096); std::vector<float> f(4096);
    for (uint32_t base = 0; base < 1u << 24; base += 4096) {
        for (uint32_t i = 0; i < 4096; ++i) in[i] = (base + i) | base << 12;
        depth24_from_buffer(f.data(), in.data(), 4096);
        depth24_to_buffer(out.data(), f.data(), 4096);
        for (uint32_t i = 0; i < 4096; ++i) if (out[i] != base + i || !(f[i] >= 0.0f && f[i] <= 1.0f)) { printf("D24 %x -> %x\n", base + i, out[i]); return 1; }
    }
    const float odd[] = {-1.0f, -0.0f, 2.0f, INFINITY, -INFINITY, NAN}; uint32_t got[6];
    depth24_to_buffer(got, odd, 6);
    if (got[0] || got[1] || got[2] != 0xffffff || got[3] != 0xffffff || got[4] || got[5]) { puts("D24 clamp"); return 1; }
#endif
    /* depth without stencil: a box out and back, no staging texture in a depth format */
    for (unsigned format : {unsigned(PIPE_FORMAT_Z32_FLOAT), unsigned(PIPE_FORMAT_Z16_UNORM)})
        for (unsigned at_slice = 0; at_slice < 3; ++at_slice) /* one slice alone (EXP3297), then each of two */
            for (unsigned mip = 0; mip < LEVELS; ++mip) {
                const unsigned plane = 0, layers = at_slice ? 2 : 1, slice = at_slice ? at_slice - 1 : 0, n = format == PIPE_FORMAT_Z16_UNORM ? 2 : 4, w = 5, h = 4;
                Store *t = make(pipe_format(format), W, H, layers, LEVELS, 1), *same = make(pipe_format(format), W, H, layers, LEVELS, 1);
                Store *buffer = make(PIPE_FORMAT_NONE, 16384, 1, 1, 1, 3);
                t->r.flags = PIPE_RESOURCE_FLAG_UNMAPPABLE;
                AGX_D3D12_BUFFER tex = {&t->r}, buf = {&buffer->r, 0, 16384};
                AGX_D3D12_TEXTURE_COPY c = {};
                c.Texture = &tex; c.Buffer = &buf; c.Level = mip; c.Layer = slice; c.X = 3; c.Y = 1; c.Width = w; c.Height = h; c.Depth = 1;
                c.Offset = AT; c.Pitch = PITCH; c.SlicePitch = PITCH * h; c.ToBuffer = 1;
                AgxWin32AsahiResourceRelease(&owner.DownloadStaging); AgxWin32AsahiResourceRelease(&owner.UploadStaging);
                CHECK(AgxD3d12OwnerCopyTexture(&owner, &c) == S_OK);
                CHECK(owner.DownloadStaging && !util_format_is_depth_or_stencil(owner.DownloadStaging->format));
                for (unsigned y = 0; y < h; ++y) CHECK(!memcmp(buffer->level[0][0].data() + AT + y * PITCH, texel(t, mip, slice, 3, 1 + y), w * n));
                for (unsigned i = AT; i < AT + h * PITCH; ++i) buffer->level[0][0][i] ^= 0x5a;
                c.ToBuffer = 0;
                CHECK(AgxD3d12OwnerCopyTexture(&owner, &c) == S_OK);
                CHECK(owner.UploadStaging && !util_format_is_depth_or_stencil(owner.UploadStaging->format));
                for (unsigned z = 0; z < layers; ++z) for (unsigned l = 0; l < LEVELS; ++l)
                    for (unsigned y = 0; y < unsigned(H >> l); ++y) for (unsigned x = 0; x < unsigned(W >> l); ++x) {
                        const bool in = z == slice && l == mip && x >= 3 && x < 3 + w && y >= 1 && y < 1 + h;
                        CHECK(!memcmp(texel(t, l, z, x, y), in ? buffer->level[0][0].data() + AT + (y - 1) * PITCH + (x - 3) * n : texel(same, l, z, x, y), n));
                    }
                AGX_D3D12_TEXTURE_COPY bad = c; set_plane(bad, 1, 0); CHECK(AgxD3d12OwnerCopyTexture(&owner, &bad) == E_INVALIDARG);
            }
    puts("PASS");
}
'''


SCENE = r'''
#include <cstdint>
#include <cstdio>
typedef uint64_t APPLE_AGX_U64; typedef uint32_t APPLE_AGX_U32; typedef uint16_t APPLE_AGX_U16;
enum { PIPE_BUFFER, PIPE_TEXTURE_2D };
struct agx_va { uint64_t addr; };
struct agx_bo { agx_va *va; };
struct pipe_screen {};
struct pipe_resource { int target; pipe_screen *screen; };
struct pipe_context { pipe_screen *screen; };
struct agx_resource { pipe_resource base; agx_bo *bo; struct { unsigned tiling; bool compressed; } layout; agx_resource *separate_stencil; };
struct agx_batch {};
struct agx_context { pipe_context base; bool any_faults; };
static agx_resource *agx_resource_(pipe_resource *r) { return (agx_resource *)r; }
static agx_context *agx_context_(pipe_context *c) { return (agx_context *)c; }
static agx_batch the_batch;
static agx_batch *heap_batch(agx_context *, int) { return &the_batch; }
static void agx_batch_init_state(agx_batch *) {}
static const agx_resource *seen[8]; static unsigned count;
static void agx_batch_reads(agx_batch *, agx_resource *r) { seen[count++] = r; }
#define agx_resource(r) agx_resource_(r)
#define agx_context(c) agx_context_(c)
/* PRODUCTION */
#undef agx_resource
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
    pipe_screen screen; agx_va va[3] = {{0x100000}, {0x200000}, {0x300000}}; agx_bo bo[3] = {{&va[0]}, {&va[1]}, {&va[2]}};
    struct agx_resource stencil = {{PIPE_TEXTURE_2D, &screen}, &bo[1], {1, false}, nullptr}, depth = {{PIPE_TEXTURE_2D, &screen}, &bo[0], {1, true}, &stencil},
                 color = {{PIPE_TEXTURE_2D, &screen}, &bo[0], {1, true}, nullptr};
    /* a stencil descriptor in a heap: a new stencil BO or layout must repack it; colour keys are as they were */
    const uint64_t key = AgxWin32AsahiResourceLayoutKey(&depth.base);
    CHECK(AgxWin32AsahiResourceLayoutKey(&color.base) == (0x100000ull ^ 1ull << 56 ^ 1ull << 62));
    stencil.bo = &bo[2]; CHECK(AgxWin32AsahiResourceLayoutKey(&depth.base) != key);
    stencil.bo = &bo[1]; CHECK(AgxWin32AsahiResourceLayoutKey(&depth.base) == key);
    stencil.layout.compressed = true; CHECK(AgxWin32AsahiResourceLayoutKey(&depth.base) != key);
    /* a copy into the stencil plane writes that BO alone: its writer is flushed for a heap reader */
    agx_context ctx = {{&screen}, false}; pipe_resource *read[2] = {&depth.base, &color.base};
    AgxWin32AsahiBatchReadResources(&ctx.base, read, 2, 1);
    CHECK(count == 3 && seen[0] == &depth && seen[1] == &stencil && seen[2] == &color);
    puts("PASS");
}
'''


def build_and_run(case, source, flags=()):
    build, mesa = local_tree('accelerated-desktop-ad03', 'mesa-build'), local_tree('reference', 'mesa')
    if not build or not mesa:
        raise unittest.SkipTest('pinned Mesa reference and host build not present')
    with tempfile.TemporaryDirectory(prefix='stencil-planes-') as tmp:
        src, exe = Path(tmp) / 'planes.cpp', Path(tmp) / 'planes'
        src.write_text(source)
        libs = [build / p for p in ('src/util/libmesa_util.a', 'src/util/libmesa_util_simd.a',
                                    'src/c11/impl/libmesa_util_c11.a', 'src/util/blake3/libblake3.a')]
        r = subprocess.run([os.environ.get('CXX', 'clang++'), '-std=c++17', '-O1', '-fsanitize=address,undefined', *flags,
                            *host_flags(build), '-I' + str(mesa / 'src/gallium/include'), str(src), '-o', str(exe),
                            *map(str, libs), '-L/opt/homebrew/opt/zstd/lib', '-lzstd', '-lz', '-lpthread'],
                           capture_output=True, text=True)
        case.assertEqual(r.returncode, 0, r.stderr[-6000:])
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=300)
        case.assertEqual(r.returncode, 0, r.stdout[-2000:] + r.stderr[-3000:])
        case.assertIn('PASS', r.stdout)


class StencilPlanes(unittest.TestCase):
    def test_copies_are_recorded_by_plane_slice_and_mip(self):
        ddi = DDI.read_text()
        base = (ROOT / 'tests/d3d12_volume_record_fixture.cpp').read_text().split('int main()')[0]
        base = re.sub(r'static UINT AgxD3d12FormatBlock[^\n]*\n', '', base)
        base = base.replace('/* ACTUAL_RECORD_TYPES */', '''using DXGI_FORMAT = UINT;
enum : UINT { DXGI_FORMAT_R32G8X24_TYPELESS = 19, DXGI_FORMAT_D32_FLOAT_S8X24_UINT = 20, DXGI_FORMAT_R24G8_TYPELESS = 44, DXGI_FORMAT_D24_UNORM_S8_UINT = 45 };
static UINT AgxD3d12FormatBlockBytes(UINT f) { return f == 19 || f == 20 ? 8 : f == 60 ? 1 : 4; }
static UINT AgxD3d12FormatBlock(UINT f, unsigned *w, unsigned *h) { *w = *h = 1; return AgxD3d12FormatBlockBytes(f); }
''' + block(ddi, 'struct AgxD3d12TextureCopy {') + ';\n' + block(ddi, 'struct AgxD3d12TextureRegionCopy {') + ';')
        code = '\n'.join(block(ddi, m) for m in ('static UINT TexturePlanes(', 'static bool TextureSubresource(') if m in ddi)
        code += block(ddi, 'struct AgxD3d12CopySide {') + ';\n' + '\n'.join(block(ddi, m) for m in (
            'static bool CopySide(', 'static bool LineSubresource(', 'static void CopyLineTextureRegion(',
            'static void CopyVolumeTextureRegion(', 'static VOID APIENTRY CopyTextureRegion('))
        build_and_run(self, base.replace('/* ACTUAL_RECORDING */', code) + RECORD)

    def test_the_owner_moves_one_plane_and_nothing_else(self):
        owner, header = (WINSYS / 'agx_d3d12_windows.cpp').read_text(), (WINSYS / 'agx_d3d12_windows.h').read_text()
        records = ''
        for name in ('AGX_D3D12_TEXTURE_COPY', 'AGX_D3D12_PLANE_POINT'):
            end = header.find('} ' + name + ';')
            if end >= 0:
                records += header[header.rfind('typedef struct {', 0, end):end] + '} ' + name + ';\n'
        functions = ['static unsigned block_bytes(',
                     'static unsigned texture_block(enum pipe_format format, unsigned *bw, unsigned *bh) {',
                     'static unsigned level_extent(unsigned extent, unsigned level) {',
                     'static unsigned texture_layer_extent(const struct pipe_resource *resource,unsigned level) {',
                     'static enum pipe_format bc_staging_format(', 'static void gpu_copy_blocks(',
                     'static bool combined_depth_stencil(', 'static bool depth_texture(', 'struct COPY_PLANE {', 'static bool copy_plane(',
                     'static void gpu_copy_plane(', 'static void depth24_to_buffer(', 'static void depth24_from_buffer(',
                     'extern "C" HRESULT AgxD3d12OwnerCopyPlane(', 'static HRESULT staged_upload(',
                     'static HRESULT staged_download(', 'extern "C" HRESULT AgxD3d12OwnerCopyTexture(']
        code = '\n'.join(block(owner, m) + (';' if m.startswith('struct') else '') for m in functions if m in owner)
        build_and_run(self, OWNER.replace('/* HEADER */', records).replace('/* PRODUCTION */', code),
                      ['-DHAVE_PLANES'] if 'AgxD3d12OwnerCopyPlane(' in owner else [])

    def test_heap_descriptors_follow_the_stencil_resource(self):
        scene = (WINSYS / 'agx_win32_asahi_scene.c').read_text()
        names = ('static APPLE_AGX_U64 layout_key(', 'APPLE_AGX_U64 AgxWin32AsahiResourceLayoutKey(', 'void AgxWin32AsahiBatchReadResources(')
        code = '\n'.join(block(scene, m) for m in names if m in scene)
        build_and_run(self, SCENE.replace('/* PRODUCTION */', code))


if __name__ == '__main__':
    unittest.main()
