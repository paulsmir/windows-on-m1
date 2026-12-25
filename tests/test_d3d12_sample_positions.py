"""Programmable sample positions and the resolve modes, with the real code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With the standard positions PPP_MULTISAMPLECTL of every batch stays Asahi's
  own word and no batch ends early (GravityMark never calls
  SetSamplePositions).
- The word is one per render pass: a draw with other positions that joined a
  batch with draws would move the samples of those draws, and a word that
  stays after (0, 0, NULL) would move those of every later draw.
- The D3D position is counted from the pixel centre, y in the high nibble.
- A MIN or MAX resolve that compares signed values as unsigned, leaves a
  sample out or takes the wrong plane.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from test_d3d12_stencil_planes import build_and_run
from test_d3d12_view_mapping import block
from test_dxbc_to_nir import local_tree

ROOT = Path(__file__).resolve().parents[1]
DDI = ROOT / 'drivers/apple-agx/d3d12/agx_d3d12_ddi.cpp'
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
LIFECYCLE = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-batch-lifecycle.py'
POSITIONS = WINSYS / 'agx_win32_sample_positions.h'

LIST = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include POSITIONS
#define APPLE_AGX_D3D12_NATIVE_OWNER 1
#define VOID void
#define APIENTRY
#define E_INVALIDARG -1
#define S_OK 0
#define FALSE 0
typedef unsigned UINT; typedef int HRESULT, BOOL;
struct D3D12DDI_HCOMMANDLIST { void *pDrvPrivate; };
struct D3D12DDI_SAMPLE_POSITION { int8_t X, Y; };
struct AgxD3d12CommandList { UINT sample_count, sample_word; };
static BOOL on = 1; static UINT errors;
static BOOL SamplePositionsEnabled() { return on; }
static void ReportRejectedListError(D3D12DDI_HCOMMANDLIST, HRESULT) { ++errors; }
static void AdmissionUmdDiagnostic(const char *, HRESULT, const UINT *, UINT) {}
/* PRODUCTION */
int main() {
  AgxD3d12CommandList l = {}; D3D12DDI_HCOMMANDLIST h = {&l};
  auto is = [&](UINT count, UINT word) { return l.sample_count == count && l.sample_word == word; };
  /* the standard patterns of D3D (D3D11_STANDARD_MULTISAMPLE_PATTERN) are the words of Asahi */
  D3D12DDI_SAMPLE_POSITION one[1] = {{0, 0}}, two[2] = {{4, 4}, {-4, -4}}, four[4] = {{-2, -6}, {6, -2}, {-6, 2}, {2, 6}};
  SetSamplePositions(h, 1, 1, one); assert(is(1, 0x88));
  SetSamplePositions(h, 2, 1, two); assert(is(2, 0x44cc));
  SetSamplePositions(h, 4, 1, four); assert(is(4, 0xeaa26e26));
  D3D12DDI_SAMPLE_POSITION corner[4] = {{-8, 7}, {7, -8}, {-1, 0}, {3, -5}};
  SetSamplePositions(h, 4, 1, corner); assert(is(4, 0x3b870ff0));
  /* dropped: the last pattern stays */
  D3D12DDI_SAMPLE_POSITION out[2] = {{0, 0}, {8, 0}}, low[2] = {{0, -9}, {0, 0}};
  SetSamplePositions(h, 2, 1, out); SetSamplePositions(h, 2, 1, low); SetSamplePositions(h, 3, 1, four); SetSamplePositions(h, 4, 0, four);
  SetSamplePositions(h, 4, 3, four); SetSamplePositions(h, 4, 1, nullptr); SetSamplePositions(h, 0, 1, four);
  assert(is(4, 0x3b870ff0) && !errors);
  SetSamplePositions(h, 8, 1, four); assert(is(0, 0) && !errors); /* no pipeline has 8 samples */
  SetSamplePositions(h, 4, 1, corner); SetSamplePositions(h, 0, 0, nullptr); assert(is(0, 0) && !errors);
  SetSamplePositions(h, 1, 4, four); assert(errors == 1 && is(0, 0)); /* tier 2 */
  on = 0; SetSamplePositions(h, 0, 0, nullptr); assert(errors == 1);
  SetSamplePositions(h, 4, 1, four); assert(errors == 2 && is(0, 0));
}
'''

BATCH = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include POSITIONS
#define unlikely(x) (x)
#define UNREACHABLE(x) assert(!x)
struct agx_context;
struct agx_batch { struct agx_context *ctx; struct { unsigned nr_samples; } tilebuffer_layout; struct { uint32_t ppp_multisamplectl; } uniforms;
                   bool initialized; unsigned draws; };
struct agx_context { bool any_faults; struct agx_batch *batch; struct agx_batch slot; unsigned samples, flushes; uint32_t submitted[8];
                     uint32_t windows_sample_word; uint8_t windows_sample_count; bool windows_sample_used; };
static struct agx_context *agx_context(struct agx_context *c) { return c; }
#define pipe_context agx_context
static struct agx_batch *agx_get_batch(struct agx_context *ctx) {
  if (!ctx->batch) { ctx->batch = &ctx->slot; memset(&ctx->slot, 0, sizeof(ctx->slot)); ctx->slot.ctx = ctx; ctx->slot.tilebuffer_layout.nr_samples = ctx->samples; }
  return ctx->batch; }
static void agx_flush_batch_for_reason(struct agx_context *ctx, struct agx_batch *batch, const char *reason) {
  (void)reason; assert(batch == ctx->batch); ctx->submitted[ctx->flushes++] = batch->uniforms.ppp_multisamplectl; ctx->batch = 0; }
/* PRODUCTION */
static void init(struct agx_batch *batch) { if (batch->initialized) return; batch->initialized = true;
/* INIT */
}
static void clear(struct agx_context *ctx) { init(agx_get_batch(ctx)); }
static uint32_t draw(struct agx_context *ctx) {
/* WRAPPER */
  struct agx_batch *batch = agx_get_batch(ctx); init(batch); ++batch->draws; return batch->uniforms.ppp_multisamplectl; }
int main(void) {
  static const uint32_t standard[5] = {0, 0x88, 0x44cc, 0, 0xeaa26e26};
  for (unsigned n = 1; n <= 4; n += n) {
    /* never called: Asahi's words, and one batch for everything */
    struct agx_context plain = {.samples = n};
    clear(&plain);
    for (unsigned i = 0; i < 100; ++i) assert(draw(&plain) == standard[n] && standard[n] == agx_default_sample_positions(n));
    assert(!plain.flushes && !plain.windows_sample_used);
    struct agx_context c = {.samples = n};
    assert(draw(&c) == standard[n]);
    AgxWin32AsahiSetSamplePositions(&c, n, standard[n]); assert(draw(&c) == standard[n] && !c.flushes); /* the same positions */
    AgxWin32AsahiSetSamplePositions(&c, n, 0x1234u); assert(draw(&c) == 0x1234u && c.flushes == 1 && c.submitted[0] == standard[n]);
    assert(draw(&c) == 0x1234u && c.flushes == 1);
    AgxWin32AsahiSetSamplePositions(&c, 0, 0); assert(draw(&c) == standard[n] && c.flushes == 2 && c.submitted[1] == 0x1234u);
    AgxWin32AsahiSetSamplePositions(&c, n == 4 ? 2 : 4, 0x55u); assert(draw(&c) == standard[n] && c.flushes == 2); /* another sample count */
    /* cleared, then the positions: the clear stays in the batch of the draw */
    struct agx_context d = {.samples = n};
    clear(&d); AgxWin32AsahiSetSamplePositions(&d, n, 0x77u); assert(draw(&d) == 0x77u && !d.flushes);
  }
  return 0;
}
'''

# one pixel of u_blitter's draw: ureg calls run at once on four registers
SHADER = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#define MESA_SHADER_FRAGMENT 0
enum tgsi_texture_type { TGSI_TEXTURE_2D_MSAA = 1, TGSI_TEXTURE_2D_ARRAY_MSAA };
enum tgsi_return_type { TGSI_RETURN_TYPE_UINT = 1, TGSI_RETURN_TYPE_SINT, TGSI_RETURN_TYPE_FLOAT };
enum { TGSI_SEMANTIC_GENERIC, TGSI_SEMANTIC_COLOR, TGSI_INTERPOLATE_LINEAR, TGSI_INTERPOLATE_PERSPECTIVE, TGSI_WRITEMASK_XY = 3, TGSI_WRITEMASK_W = 8 };
struct pipe_context { struct { struct { bool prefer_persp; } caps; } *screen; };
typedef union { float f; int32_t i; uint32_t u; } V;
struct ureg_program { int n; };
struct ureg_src { V v[4]; };
struct ureg_dst { V *v; unsigned mask; };
static V regs[8][4]; static struct ureg_program prog; static V sample[4]; static enum tgsi_return_type fetched; static enum tgsi_texture_type target_; static unsigned fetches;
static struct ureg_program *ureg_create(int s) { (void)s; prog.n = 0; memset(regs, 0, sizeof(regs)); return &prog; }
static struct ureg_src ureg_DECL_sampler(struct ureg_program *u, int i) { (void)u; (void)i; return (struct ureg_src){0}; }
static void ureg_DECL_sampler_view(struct ureg_program *u, int i, enum tgsi_texture_type t, enum tgsi_return_type a, int b, int c, int d) { (void)u; (void)i; (void)b; (void)c; (void)d; target_ = t; fetched = a; }
static struct ureg_src ureg_DECL_fs_input(struct ureg_program *u, int s, int i, int m) { (void)u; (void)s; (void)i; (void)m; return (struct ureg_src){{{17.5f}, {9.5f}, {3.0f}, {1.0f}}}; }
static struct ureg_dst reg(struct ureg_program *u) { return (struct ureg_dst){regs[u->n++], 15}; }
#define ureg_DECL_output(u, s, i) reg(u)
#define ureg_DECL_temporary(u) reg(u)
static struct ureg_dst ureg_writemask(struct ureg_dst d, unsigned m) { d.mask &= m; return d; }
static struct ureg_src ureg_src(struct ureg_dst d) { struct ureg_src s; memcpy(s.v, d.v, sizeof(s.v)); return s; }
static struct ureg_src ureg_imm1u(struct ureg_program *u, unsigned x) { (void)u; struct ureg_src s; for (int c = 0; c < 4; ++c) s.v[c].u = x; return s; }
#define EACH(e) do { (void)u; for (int c = 0; c < 4; ++c) if (d.mask >> c & 1) { e; } } while (0)
#define OP2(name, field, test) static void name(struct ureg_program *u, struct ureg_dst d, struct ureg_src a, struct ureg_src b) { EACH(d.v[c] = a.v[c].field test b.v[c].field ? a.v[c] : b.v[c]); }
OP2(ureg_MIN, f, <) OP2(ureg_MAX, f, >) OP2(ureg_IMIN, i, <) OP2(ureg_IMAX, i, >) OP2(ureg_UMIN, u, <) OP2(ureg_UMAX, u, >)
static void ureg_MOV(struct ureg_program *u, struct ureg_dst d, struct ureg_src a) { EACH(d.v[c] = a.v[c]); }
static void ureg_FLR(struct ureg_program *u, struct ureg_dst d, struct ureg_src a) { EACH(d.v[c].f = floorf(a.v[c].f)); }
static void ureg_F2I(struct ureg_program *u, struct ureg_dst d, struct ureg_src a) { EACH(d.v[c].i = (int)a.v[c].f); }
static void ureg_TXF(struct ureg_program *u, struct ureg_dst d, enum tgsi_texture_type t, struct ureg_src at, struct ureg_src s) {
  (void)s; assert(t == target_ && at.v[0].i == 17 && at.v[1].i == 9 && at.v[2].i == 3 && at.v[3].u < 4); ++fetches; EACH(d.v[c] = sample[at.v[3].u]); }
static void ureg_END(struct ureg_program *u) { (void)u; }
static void *ureg_create_shader_and_destroy(struct ureg_program *u, struct pipe_context *p) { (void)u; (void)p; return regs[0]; }
/* PRODUCTION */
int main(void) {
  __typeof__(*((struct pipe_context *)0)->screen) screen = {0}; struct pipe_context pipe = {&screen};
  const uint32_t bits[4] = {0x3f000000u, 0xbf800000u /* -1.0f, the largest unsigned, the least signed */, 0x40000000u, 5u};
  memcpy(sample, bits, sizeof(bits));
  for (unsigned kind = 0; kind < 3; ++kind)
    for (unsigned samples = 2; samples <= 4; samples += 2)
      for (int max = 0; max < 2; ++max) {
        fetches = 0;
        const V *out = AgxWin32AsahiCreateMinMaxResolve(&pipe, kind == 1, samples, kind, max);
        unsigned want = 0;
        for (unsigned i = 1; i < samples; ++i) {
          const int above = kind == 0 ? sample[i].f > sample[want].f : kind == 1 ? sample[i].u > sample[want].u : sample[i].i > sample[want].i;
          if (above == max) want = i;
        }
        for (int c = 0; c < 4; ++c) assert(out[c].u == bits[want]);
        assert(fetches == samples && target_ == (kind == 1 ? TGSI_TEXTURE_2D_ARRAY_MSAA : TGSI_TEXTURE_2D_MSAA) &&
               fetched == (kind == 0 ? TGSI_RETURN_TYPE_FLOAT : kind == 1 ? TGSI_RETURN_TYPE_UINT : TGSI_RETURN_TYPE_SINT));
      }
  return 0;
}
'''

OWNER = r'''
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "pipe/p_context.h"
#include "pipe/p_screen.h"
#include "pipe/p_state.h"
#include "util/format/u_format.h"
using UINT = unsigned; using HRESULT = int; using DXGI_FORMAT = pipe_format;
#define S_OK 0
#define E_INVALIDARG (-1)
#define E_OUTOFMEMORY (-2)
#define E_NOTIMPL (-3)
#define E_FAIL (-4)
#define FALSE 0
#define SUCCEEDED(x) ((x) >= 0)
struct AGX_D3D12_BUFFER { void *Resource; };
struct AGX_D3D12_OWNER { pipe_context *Context; unsigned PendingCopies; void *MinMaxFs[2][2][3][2]; };
struct OwnerLock { explicit OwnerLock(AGX_D3D12_OWNER *) {} };
template <class... T> static void receipt(const char *, HRESULT, T...) {}
/* HEADER */
static pipe_format FormatTranslate(DXGI_FORMAT f, int) { return f; }
static pipe_resource stencil;
static pipe_resource *AgxWin32AsahiStencilPlane(pipe_resource *) { return &stencil; }
static unsigned made, plain, averaged; static int array_, max_; static unsigned samples_, kind_; static pipe_blit_info last; static void *last_fs;
static void *AgxWin32AsahiCreateMinMaxResolve(pipe_context *, int a, unsigned s, unsigned k, int m) { array_ = a; samples_ = s; kind_ = k; max_ = m; return reinterpret_cast<void *>(uintptr_t(++made)); }
static int AgxWin32AsahiBlitShader(pipe_context *, const pipe_blit_info *b, void *fs) { last = *b; last_fs = fs; return 1; }
static void blit(pipe_context *, const pipe_blit_info *b) { last = *b; ++averaged; }
extern "C" HRESULT AgxD3d12OwnerResolve(AGX_D3D12_OWNER *, const AGX_D3D12_BUFFER *, unsigned, unsigned, const AGX_D3D12_BUFFER *, unsigned, DXGI_FORMAT, const AGX_D3D12_RESOLVE_REGION *) { ++plain; return S_OK; }
static unsigned block_bytes(enum pipe_format f) { return util_format_description(f)->block.bits / 8; }
/* PRODUCTION */
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
int main() {
  pipe_screen screen = {}; pipe_context pipe = {}; pipe.screen = &screen; pipe.blit = blit;
  screen.is_format_supported = [](pipe_screen *, pipe_format f, pipe_texture_target, unsigned, unsigned, unsigned) { return f != PIPE_FORMAT_R32G32B32_FLOAT; };
  AGX_D3D12_OWNER owner = {}; owner.Context = &pipe;
  pipe_resource s = {}, d = {};
  s.target = PIPE_TEXTURE_2D_ARRAY; s.width0 = 32; s.height0 = 16; s.array_size = 2; s.nr_samples = 4;
  d.target = PIPE_TEXTURE_2D; d.width0 = 128; d.height0 = 64; d.array_size = 1; d.last_level = 1;
  AGX_D3D12_BUFFER sb = {&s}, db = {&d};
  const AGX_D3D12_RESOLVE_REGION r = {40, 8, 4, 2, 20, 14};
  auto run = [&](pipe_format sf, pipe_format df, pipe_format view, unsigned plane, unsigned mode) {
    s.format = sf; d.format = df; last = {}; last_fs = nullptr;
    return AgxD3d12OwnerResolveSamples(&owner, &db, 1, 0, plane, &sb, 1, plane, view, &r, mode);
  };
  auto formats = [&](pipe_format f) { return last.src.format == f && last.dst.format == f; };
  /* the colour of AVERAGE is the resolve there was */
  CHECK(run(PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, 0, 3) == S_OK && plain == 1 && !averaged);
  CHECK(run(PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8G8B8A8_SRGB, 0, 1) == S_OK && formats(PIPE_FORMAT_R8G8B8A8_UNORM));
  CHECK(last.src.box.x == 4 && last.src.box.y == 2 && last.src.box.z == 1 && last.src.box.width == 20 && last.src.box.height == 14 && last.src.box.depth == 1);
  CHECK(last.dst.box.x == 40 && last.dst.box.y == 8 && last.dst.box.z == 0 && last.dst.box.width == 20 && last.dst.box.height == 14 && last.dst.level == 1 && last.src.level == 0);
  CHECK(made == 1 && array_ && samples_ == 4 && !kind_ && !max_);
  void *const first = last_fs;
  CHECK(run(PIPE_FORMAT_R16G16_FLOAT, PIPE_FORMAT_R16G16_FLOAT, PIPE_FORMAT_R16G16_FLOAT, 0, 1) == S_OK && made == 1 && last_fs == first); /* one shader for all */
  CHECK(run(PIPE_FORMAT_R32_SINT, PIPE_FORMAT_R32_SINT, PIPE_FORMAT_R32_SINT, 0, 2) == S_OK && made == 2 && kind_ == 2 && max_);
  CHECK(run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 0, 2) == S_OK && made == 3 && kind_ == 1 && max_ && last_fs != first);
  /* depth and stencil: each plane through its own resource and format */
  CHECK(run(PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_R32_FLOAT, 0, 1) == S_OK && formats(PIPE_FORMAT_R32_FLOAT) && last_fs == first);
  CHECK(run(PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_R32_FLOAT, PIPE_FORMAT_R32_FLOAT, 0, 3) == S_OK && averaged == 1 && formats(PIPE_FORMAT_R32_FLOAT));
  CHECK(run(PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_R16_UNORM, 0, 2) == S_OK && formats(PIPE_FORMAT_R16_UNORM));
  CHECK(run(PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_NONE, 0, 1) == S_OK && formats(PIPE_FORMAT_R32_FLOAT) && last.src.resource == &s);
  stencil = s;
  CHECK(run(PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_NONE, 1, 2) == S_OK && formats(PIPE_FORMAT_R8_UINT) &&
        last.src.resource == &stencil && last.dst.resource == &stencil && last_fs != first);
  /* refused: a stencil average, D24 into a plain float, another element size, a plane colour does not have, the rectangle, the counts */
  CHECK(run(PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_NONE, 1, 3) < 0);
  CHECK(run(PIPE_FORMAT_Z24_UNORM_S8_UINT, PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_NONE, 0, 1) < 0);
  CHECK(run(PIPE_FORMAT_Z32_FLOAT, PIPE_FORMAT_Z16_UNORM, PIPE_FORMAT_R32_FLOAT, 0, 1) < 0);
  CHECK(run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 1, 1) < 0 && run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 0, 0) < 0);
  CHECK(run(PIPE_FORMAT_R32G32B32_FLOAT, PIPE_FORMAT_R32G32B32_FLOAT, PIPE_FORMAT_R32G32B32_FLOAT, 0, 1) == E_NOTIMPL);
  s.width0 = 23; CHECK(run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 0, 1) < 0); s.width0 = 32;
  d.nr_samples = 4; CHECK(run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 0, 1) < 0); d.nr_samples = 0;
  s.nr_samples = 1; CHECK(run(PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, PIPE_FORMAT_R32_UINT, 0, 1) < 0);
  puts("PASS");
}
'''


class SamplePositions(unittest.TestCase):
    def execute(self, program, language, *standard):
        with tempfile.TemporaryDirectory() as directory:
            unit, binary = Path(directory) / ('unit.' + language), Path(directory) / 'unit'
            unit.write_text(program.replace('#include POSITIONS', '#include "%s"' % POSITIONS))
            built = subprocess.run([os.environ.get('CXX' if language == 'cpp' else 'CC', 'clang++' if language == 'cpp' else 'clang'),
                                    *standard, '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(unit), '-lm', '-o', str(binary)],
                                   capture_output=True, text=True)
            self.assertEqual(built.returncode, 0, built.stderr[-5000:])
            ran = subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)

    def test_the_list_packs_keeps_and_drops_patterns(self):
        self.execute(LIST.replace('/* PRODUCTION */', block(DDI.read_text(), 'static VOID APIENTRY SetSamplePositions(')), 'cpp', '-std=c++17')

    def test_a_batch_has_one_word_and_the_standard_one_by_default(self):
        mesa = local_tree('reference', 'mesa')
        if not mesa:
            self.skipTest('pinned Mesa not present')
        script = LIFECYCLE.read_text()
        stock = (mesa / 'src/gallium/drivers/asahi/agx_state.c').read_text()
        start = stock.index('static uint32_t\nagx_default_sample_positions(')
        default = stock[start:stock.index('\n}', start) + 3]
        # the replacement of the one line that writes the word, and that the line is still the only one
        old, new = re.search(r"s=replace\(s,'''(   batch->uniforms\.ppp_multisamplectl =.*?)''','''(.*?)'''\)", script, re.S).groups()
        self.assertEqual(stock.count('ppp_multisamplectl'), 1)
        self.assertEqual(stock.count(old), 1)
        helper = re.search(r"sample_positions='''(.*?)'''", script, re.S).group(1)
        wrapper = re.search(r"wrapper=signature\+'''(\{.*?\n\})\n'''", script, re.S).group(1)
        call = re.search(r'   if \(unlikely\(ctx->windows_sample_used\)[^;]*;', wrapper).group(0)
        # after the legalization, which may end the batch, and before the bindings join it
        self.assertLess(wrapper.index('agx_legalize_xfb(ctx);'), wrapper.index(call))
        self.assertLess(wrapper.index(call), wrapper.index('bindings(ctx->windows_draw_bindings_data)'))
        setter = block((WINSYS / 'agx_win32_asahi_scene.c').read_text(), 'void AgxWin32AsahiSetSamplePositions(')
        self.execute(BATCH.replace('/* PRODUCTION */', default + helper + setter).replace('/* INIT */', new).replace('/* WRAPPER */', call), 'c', '-std=gnu11')

    def test_min_and_max_take_every_sample_in_its_own_type(self):
        code = block((WINSYS / 'agx_win32_asahi_scene.c').read_text(), 'void *AgxWin32AsahiCreateMinMaxResolve(')
        self.execute(SHADER.replace('/* PRODUCTION */', code).replace('#include <assert.h>', '#include <assert.h>\n#include <stdbool.h>', 1), 'c', '-std=gnu11')

    def test_the_owner_picks_plane_format_and_shader(self):
        owner, header = (WINSYS / 'agx_d3d12_windows.cpp').read_text(), (WINSYS / 'agx_d3d12_windows.h').read_text()
        end = header.index('} AGX_D3D12_RESOLVE_REGION;')
        records = header[header.rindex('typedef struct {', 0, end):end] + '} AGX_D3D12_RESOLVE_REGION;\n'
        records += re.search(r'enum \{ AGX_D3D12_RESOLVE_MIN[^;]*;', header).group(0)
        names = ('static unsigned level_extent(unsigned extent, unsigned level) {', 'static bool combined_depth_stencil(', 'struct COPY_PLANE {',
                 'static bool copy_plane(', 'static bool resolve_region_valid(', 'static bool depth_stencil_resource(',
                 'static bool resolve_plane(', 'extern "C" HRESULT AgxD3d12OwnerResolveSamples(')
        code = '\n'.join(block(owner, n) + (';' if n.startswith('struct') else '') for n in names)
        build_and_run(self, OWNER.replace('/* HEADER */', records).replace('/* PRODUCTION */', code))

    def test_the_tier_is_offered_by_the_switch_alone(self):
        ddi = DDI.read_text()
        self.assertEqual(ddi.count('->ProgrammableSamplePositionsTier'), 1)
        before = ddi[:ddi.index('->ProgrammableSamplePositionsTier')]
        self.assertIn('SamplePositionsEnabled()', before[before.rindex('if ('):])


if __name__ == '__main__':
    unittest.main()
