/* Owner clears against a pixel model of the device: pipe->clear clears the
 * bound level, the blitter quads clear a rectangle of the planes the bound
 * state writes. Every sample of a level is one Pixel. */
#include <cassert>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <tuple>
#include <vector>
#include "pipe/p_state.h"
#include "pipe/p_defines.h"
#include "pipe/p_context.h"
#include "util/format/u_format.h"
#include "util/format_srgb.h"
#include "util/u_math.h"
#include "util/format/format_utils.h"
#include "dxgiformat.h"
using UINT = uint32_t; using LONG = int32_t; using HRESULT = int;
#define S_OK 0
#define E_INVALIDARG ((HRESULT)0x80070057)
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_FAIL ((HRESULT)0x80004005)
#define FALSE 0
#define TRUE 1
struct RECT { LONG left, top, right, bottom; };
struct AGX_D3D12_BUFFER { void *Resource; };
struct AGX_D3D12_OWNER { pipe_context *Context; unsigned PendingDraws; bool DrawFramebufferValid; };
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
static unsigned failures, notes;
static void AdmissionUmdDiagnostic(const char *stage, HRESULT hr, const UINT *, UINT) {
  assert(!strcmp(stage, "measure-d3d12-clear-rect")); hr ? ++failures : ++notes; }
static LONG InterlockedExchange(volatile LONG *v, LONG n) { LONG o = *v; *v = n; return o; }
static enum pipe_format FormatTranslate(DXGI_FORMAT f, int depth) {
  switch (f) {
  case DXGI_FORMAT_R8G8B8A8_UNORM: return PIPE_FORMAT_R8G8B8A8_UNORM;
  case DXGI_FORMAT_R16G16B16A16_FLOAT: return PIPE_FORMAT_R16G16B16A16_FLOAT;
  case DXGI_FORMAT_R8G8B8A8_UINT: return PIPE_FORMAT_R8G8B8A8_UINT;
  case DXGI_FORMAT_R8G8B8A8_SINT: return PIPE_FORMAT_R8G8B8A8_SINT;
  case DXGI_FORMAT_R32G32B32A32_UINT: return PIPE_FORMAT_R32G32B32A32_UINT;
  case DXGI_FORMAT_R32G32B32A32_SINT: return PIPE_FORMAT_R32G32B32A32_SINT;
  case DXGI_FORMAT_D24_UNORM_S8_UINT: return depth ? PIPE_FORMAT_Z24_UNORM_S8_UINT : PIPE_FORMAT_NONE;
  case DXGI_FORMAT_D32_FLOAT: return depth ? PIPE_FORMAT_Z32_FLOAT : PIPE_FORMAT_NONE;
  default: return PIPE_FORMAT_NONE;
  }
}
/* CLAMP */
struct Pixel { pipe_color_union c; double z; unsigned s; };
struct Level { unsigned w, h; std::vector<Pixel> p; };
static std::map<std::tuple<const pipe_resource *, unsigned, unsigned>, Level> memory;
static Pixel old() { Pixel p; for (unsigned i = 0; i < 4; ++i) p.c.ui[i] = 0xabcd0000u + i; p.z = 0.25; p.s = 77; return p; }
static unsigned at(unsigned v, unsigned l) { return v >> l ? v >> l : 1; }
static Level &level(const pipe_resource *r, unsigned l, unsigned layer) {
  Level &x = memory[std::make_tuple(r, l, layer)];
  if (x.p.empty()) { x.w = at(r->width0, l); x.h = at(r->height0, l); x.p.assign(size_t(x.w) * x.h, old()); }
  return x;
}
static unsigned fast, quads, blitters;
static pipe_framebuffer_state bound;
static void set_fb(pipe_context *, const pipe_framebuffer_state *fb) { bound = *fb; }
static void paint(const pipe_surface &s, unsigned planes, const pipe_color_union *c, double z, unsigned st, unsigned x, unsigned y, unsigned w, unsigned h) {
  assert(s.texture && s.first_layer == s.last_layer && w && h);
  Level &l = level(s.texture, s.level, s.first_layer);
  assert(x + w <= l.w && y + h <= l.h);
  for (unsigned j = y; j < y + h; ++j) for (unsigned i = x; i < x + w; ++i) {
    Pixel &p = l.p[j * l.w + i];
    if (planes & PIPE_CLEAR_COLOR0) p.c = *c;
    if (planes & PIPE_CLEAR_DEPTH) p.z = z;
    if (planes & PIPE_CLEAR_STENCIL) p.s = st;
  }
}
static void clear(pipe_context *, unsigned buffers, uint32_t cm, uint8_t sm, const pipe_scissor_state *sc, const pipe_color_union *c, double z, unsigned st) {
  assert(!sc && (cm & 0xf) == 0xf && sm == 0xff); ++fast;
  const pipe_surface &s = buffers & PIPE_CLEAR_COLOR0 ? bound.cbufs[0] : bound.zsbuf;
  const pipe_color_union k = util_clamp_color(s.format, c);
  paint(s, buffers, &k, z, st, 0, 0, bound.width, bound.height);
}
/* the blitter as u_blitter.c defines it */
struct blitter_context { int saved; int constant; };
struct agx_query { int unused; };
struct agx_context { pipe_context base; blitter_context *blitter; agx_query *pipeline_statistics[PIPE_STAT_QUERY_MS_INVOCATIONS + 1]; };
#define ASAHI_CLEAR 12
#define ASAHI_SAVE_FRAGMENT_STATE 4
#define ASAHI_SAVE_FRAMEBUFFER 2
static struct agx_context ctx;
/* the PS prolog counts whenever the statistic is bound (agx_update_fs) */
static void uncounted() { assert(!ctx.pipeline_statistics[PIPE_STAT_QUERY_PS_INVOCATIONS]); }
static agx_context *agx_context_(pipe_context *p) { return reinterpret_cast<struct agx_context *>(p); }
static void agx_blitter_save(struct agx_context *, blitter_context *b, int op) {
  assert((op & 6) == 6); b->constant += (op & 8) != 0; ++b->saved; ++blitters; }
static void util_blitter_clear_render_target(blitter_context *b, pipe_surface *s, const pipe_color_union *c, unsigned x, unsigned y, unsigned w, unsigned h) {
  assert(b->saved-- == 1 && b->constant-- == 1); uncounted(); ++quads; paint(*s, PIPE_CLEAR_COLOR0, c, 0, 0, x, y, w, h); }
static void util_blitter_clear_depth_stencil(blitter_context *b, pipe_surface *s, unsigned f, double z, unsigned st, unsigned x, unsigned y, unsigned w, unsigned h) {
  assert(b->saved-- == 1 && !b->constant && (f & PIPE_CLEAR_DEPTHSTENCIL)); uncounted(); ++quads; paint(*s, f, nullptr, z, st, x, y, w, h); }
#define agx_context(p) agx_context_(p)
/* SCENE */
#undef agx_context
/* OWNER */
static blitter_context blitter; static AGX_D3D12_OWNER owner;
static void reset() { memory.clear(); fast = quads = blitters = failures = 0; owner.PendingDraws = 0; owner.DrawFramebufferValid = true; blitter.saved = 0; ctx.blitter = &blitter; }
static pipe_resource tex(unsigned w, unsigned h, unsigned layers = 1, unsigned levels = 1, pipe_texture_target t = PIPE_TEXTURE_2D_ARRAY) {
  pipe_resource r = {}; r.target = t; r.width0 = w; r.height0 = h; r.depth0 = 1; r.array_size = layers; r.last_level = levels - 1; return r; }
static bool in(const std::vector<RECT> &r, long x, long y) { for (const RECT &q : r) if (x >= q.left && x < q.right && y >= q.top && y < q.bottom) return true; return false; }
/* exactly the union of rects holds the value, everything else is old */
static void check(const pipe_resource *r, unsigned l, unsigned layer, const std::vector<RECT> &rects, unsigned planes, const pipe_color_union &c, double z, unsigned s) {
  Level &x = level(r, l, layer); const Pixel was = old();
  for (unsigned j = 0; j < x.h; ++j) for (unsigned i = 0; i < x.w; ++i) {
    const Pixel &p = x.p[j * x.w + i]; const bool hit = in(rects, i, j);
    assert(!memcmp(&p.c, hit && (planes & 1) ? &c : &was.c, sizeof(c)));
    assert(p.z == (hit && (planes & 2) ? z : was.z) && p.s == (hit && (planes & 4) ? s : was.s));
  }
}
int main() {
  ctx.base.set_framebuffer_state = set_fb; ctx.base.clear = clear; owner.Context = &ctx.base;
  const float color[4] = {0.25f, 0.5f, 0.75f, 1.0f}; pipe_color_union f = {{0.25f, 0.5f, 0.75f, 1.0f}}, zero = {};
  AGX_D3D12_BUFFER b = {};
  { /* EXP3286: one tile of an atlas; its neighbours stay */
    pipe_resource t = tex(1024, 1024); b.Resource = &t; const std::vector<RECT> r = {{256, 512, 384, 640}};
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, color, r.data(), 1) == S_OK);
    check(&t, 0, 0, r, 1, f, 0, 0); assert(!fast && quads == 1 && owner.PendingDraws == 1 && notes == 1);
    reset(); assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D32_FLOAT, 0, 0, 1, 1, 0.5f, 3, r.data(), 1) == S_OK);
    check(&t, 0, 0, r, 2, zero, 0.5, 0); assert(!fast && quads == 1 && owner.PendingDraws == 1 && notes == 1); /* named once */
  }
  pipe_resource t = tex(96, 40, 5, 3); b.Resource = &t;
  { /* several, overlapping, over every edge, empty, inverted, outside */
    const std::vector<RECT> r = {{-5, -7, 3, 4}, {2, 2, 9, 9}, {90, 30, INT_MAX, INT_MAX}, {20, 5, 20, 30}, {30, 9, 25, 12}, {96, 0, 120, 40},
                                 {0, 40, 9, 50}, {INT_MIN, INT_MIN, 0, 0}, {40, INT_MIN, 41, INT_MAX}};
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R16G16B16A16_FLOAT, 0, 0, 1, color, r.data(), r.size()) == S_OK);
    check(&t, 0, 0, {r[0], r[1], r[2], r[8]}, 1, f, 0, 0); assert(quads == 4 && !fast);
    for (unsigned flags = 1; flags <= 3; ++flags) { /* the plane not named keeps its content */
      reset(); assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D24_UNORM_S8_UINT, 0, 0, 1, flags, 2.0f, 9, r.data(), r.size()) == S_OK);
      check(&t, 0, 0, {r[0], r[1], r[2], r[8]}, flags << 1, zero, 1.0, 9); assert(quads == 4 && !fast);
    }
    const RECT none[] = {r[3], r[4], r[5], r[6], r[7]};
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, color, none, 5) == S_OK);
    check(&t, 0, 0, {}, 1, f, 0, 0); assert(!quads && !fast && !owner.PendingDraws);
  }
  { /* a level and some layers: clipped to the level, other layers and levels stay */
    const std::vector<RECT> r = {{20, 4, 60, 60}, {1, 1, 2, 2}};
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, 3, color, r.data(), 2) == S_OK);
    for (unsigned l = 0; l < 3; ++l) for (unsigned a = 0; a < 5; ++a) check(&t, l, a, l == 1 && a >= 1 && a <= 3 ? r : std::vector<RECT>{}, 1, f, 0, 0);
    assert(quads == 6 && !fast);
    reset(); assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D24_UNORM_S8_UINT, 2, 3, 2, 2, 0, 5, r.data(), 2) == S_OK);
    for (unsigned l = 0; l < 3; ++l) for (unsigned a = 0; a < 5; ++a) check(&t, l, a, l == 2 && a >= 3 ? r : std::vector<RECT>{}, 4, zero, 0, 5);
  }
  { /* integers: converted, then clamped to the format, as a whole clear is */
    const float big[4] = {300.0f, -1.0f, 7.9f, 5e9f}, low[4] = {-300.0f, 300.0f, -7.9f, -5e9f}; const RECT part = {1, 1, 5, 5}, whole = {0, 0, 96, 40};
    const struct { DXGI_FORMAT f; const float *v; unsigned want[4]; } cases[] = {
      {DXGI_FORMAT_R8G8B8A8_UINT, big, {255, 0, 7, 255}}, {DXGI_FORMAT_R32G32B32A32_UINT, big, {300, 0, 7, 0xffffffffu}},
      {DXGI_FORMAT_R8G8B8A8_SINT, low, {unsigned(-128), 127, unsigned(-7), unsigned(-128)}},
      {DXGI_FORMAT_R32G32B32A32_SINT, low, {unsigned(-300), 300, unsigned(-7), unsigned(INT_MIN)}}};
    for (const auto &k : cases) for (const RECT &r : {part, whole}) {
      pipe_color_union want; memcpy(want.ui, k.want, sizeof(want.ui));
      reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, k.f, 0, 0, 1, k.v, &r, 1) == S_OK); check(&t, 0, 0, {r}, 1, want, 0, 0);
    }
  }
  { /* whole levels keep the fast clear, alone, with others, in any plane */
    const RECT r[] = {{1, 1, 3, 3}, {-1, 0, 97, 40}, {5, 5, 9, 9}}, full = {0, 0, 96, 40};
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 2, color, nullptr, 0) == S_OK);
    check(&t, 0, 0, {full}, 1, f, 0, 0); check(&t, 0, 1, {full}, 1, f, 0, 0); assert(fast == 2 && !quads && !blitters && owner.PendingDraws == 1 && !owner.DrawFramebufferValid);
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, color, r, 3) == S_OK);
    check(&t, 0, 0, {full}, 1, f, 0, 0); assert(fast == 1 && !quads);
    for (unsigned flags = 1; flags <= 3; ++flags) {
      reset(); assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D24_UNORM_S8_UINT, 0, 0, 1, flags, 0.5f, 9, nullptr, 0) == S_OK);
      check(&t, 0, 0, {full}, flags << 1, zero, 0.5, 9); assert(fast == 1 && !quads);
    }
  }
  { /* what cannot be cleared is reported, never silently left */
    const RECT r = {1, 1, 3, 3};
    reset(); ctx.blitter = nullptr; assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, color, &r, 1) == E_FAIL && failures == 1);
    reset(); ctx.blitter = nullptr; assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D32_FLOAT, 0, 0, 1, 1, 0, 0, &r, 1) == E_FAIL && failures == 1);
  }
  { /* an open statistics query does not count a clear, and counts on after it */
    pipe_resource t = tex(8, 8); b.Resource = &t; const RECT part = {1, 1, 3, 3}; static agx_query q;
    for (auto &p : ctx.pipeline_statistics) p = &q;
    reset(); assert(AgxD3d12OwnerClearRenderTarget(&owner, &b, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, 1, color, &part, 1) == S_OK);
    assert(AgxD3d12OwnerClearDepthStencil(&owner, &b, DXGI_FORMAT_D32_FLOAT, 0, 0, 1, 1, 0.5f, 3, &part, 1) == S_OK && quads == 2);
    for (auto &p : ctx.pipeline_statistics) { assert(p == &q); p = nullptr; }
  }
}
