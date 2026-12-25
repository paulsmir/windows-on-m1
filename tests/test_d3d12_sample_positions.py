"""Programmable sample positions, with the real code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With the standard positions PPP_MULTISAMPLECTL of every batch stays Asahi's
  own word and no batch ends early (GravityMark never calls
  SetSamplePositions).
- The word is one per render pass: a draw with other positions that joined a
  batch with draws would move the samples of those draws, and a word that
  stays after (0, 0, NULL) would move those of every later draw.
- The D3D position is counted from the pixel centre, y in the high nibble.
- agx_clear holds its batch across the draws of its slow clears and then
  writes the fast ones into it. When one of those draws ended the batch for
  other positions, the fast clear went into a submitted batch: the stencil
  of a depth-stencil buffer that had only drawn depth stayed uncleared.
- A pattern of tier 2 as a list error removed the device.
- The driver's own draws (u_blitter) neither take a pattern nor end a batch.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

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
  SetSamplePositions(h, 2, 1, two); assert(is(2, 0x44cc));
  SetSamplePositions(h, 4, 1, four); assert(is(4, 0xeaa26e26));
  D3D12DDI_SAMPLE_POSITION corner[4] = {{-8, 7}, {7, -8}, {-1, 0}, {3, -5}};
  SetSamplePositions(h, 4, 1, corner); assert(is(4, 0x3b870ff0));
  /* dropped: the last pattern stays */
  D3D12DDI_SAMPLE_POSITION out[2] = {{0, 0}, {8, 0}}, low[2] = {{0, -9}, {0, 0}};
  SetSamplePositions(h, 2, 1, out); SetSamplePositions(h, 2, 1, low); SetSamplePositions(h, 3, 1, four); SetSamplePositions(h, 4, 0, four);
  SetSamplePositions(h, 4, 3, four); SetSamplePositions(h, 4, 1, nullptr); SetSamplePositions(h, 0, 1, four);
  assert(is(4, 0x3b870ff0) && !errors);
  SetSamplePositions(h, 4, 4, four); SetSamplePositions(h, 1, 4, four); assert(is(4, 0x3b870ff0) && !errors); /* tier 2: no list error, it removes the device */
  SetSamplePositions(h, 8, 1, four); assert(is(0, 0) && !errors); /* no pipeline has 8 samples */
  SetSamplePositions(h, 4, 1, four); SetSamplePositions(h, 1, 1, one); assert(is(0, 0) && !errors); /* tier 1 does not program one sample */
  SetSamplePositions(h, 4, 1, corner); SetSamplePositions(h, 0, 0, nullptr); assert(is(0, 0) && !errors);
  on = 0; SetSamplePositions(h, 0, 0, nullptr); assert(!errors);
  SetSamplePositions(h, 4, 1, four); assert(errors == 1 && is(0, 0));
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
struct blitter_context { bool running; };
struct agx_context { struct blitter_context *blitter; bool any_faults; struct agx_batch *batch; struct agx_batch slot; unsigned samples, flushes; uint32_t submitted[8];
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
struct call { unsigned SampleCount, SampleWord; };
static uint32_t owner_draw(struct agx_context *pipe, struct call *owner, struct call one) {
  const struct call *draw_ = &one;
#define draw draw_
/* OWNER */
#undef draw
  struct agx_context *ctx = pipe;
/* WRAPPER */
  struct agx_batch *batch = agx_get_batch(ctx); init(batch); ++batch->draws; return batch->uniforms.ppp_multisamplectl; }
static uint32_t draw(struct agx_context *ctx) {
/* WRAPPER */
  struct agx_batch *batch = agx_get_batch(ctx); init(batch); ++batch->draws; return batch->uniforms.ppp_multisamplectl; }
static uint32_t blitter_draw(struct agx_context *ctx) { ctx->blitter->running = true; const uint32_t word = draw(ctx); ctx->blitter->running = false; return word; }
int main(void) {
  static const uint32_t standard[5] = {0, 0x88, 0x44cc, 0, 0xeaa26e26};
  for (unsigned n = 1; n <= 4; n += n) {
    /* never called: Asahi's words, and one batch for everything */
    struct agx_context plain = {.samples = n};
    clear(&plain);
    for (unsigned i = 0; i < 100; ++i) assert(draw(&plain) == standard[n] && standard[n] == agx_default_sample_positions(n));
    assert(!plain.flushes && !plain.windows_sample_used);
    /* the same through the owner: a list without positions (always, with the switch off) never reaches the context */
    struct agx_context c12 = {.samples = n}; struct call owner = {0, 0};
    for (unsigned i = 0; i < 100; ++i) assert(owner_draw(&c12, &owner, (struct call){0, 0}) == standard[n]);
    assert(!c12.flushes && !c12.windows_sample_used);
    if (n == 1) { /* a pattern for other targets is not one for one sample */
      assert(owner_draw(&c12, &owner, (struct call){4, 0x66u}) == standard[1] && !c12.flushes);
      continue;
    }
    assert(owner_draw(&c12, &owner, (struct call){n, 0x66u}) == 0x66u && c12.flushes == 1 && owner_draw(&c12, &owner, (struct call){n, 0x66u}) == 0x66u);
    assert(owner_draw(&c12, &owner, (struct call){0, 0}) == standard[n] && c12.flushes == 2);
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
    /* u_blitter: a new batch has the standard positions, an open one is joined as it is */
    struct blitter_context blitter = {false};
    struct agx_context e = {.samples = n, .blitter = &blitter};
    AgxWin32AsahiSetSamplePositions(&e, n, 0x77u);
    assert(blitter_draw(&e) == standard[n] && blitter_draw(&e) == standard[n] && !e.flushes);
    assert(draw(&e) == 0x77u && e.flushes == 1 && blitter_draw(&e) == 0x77u && e.flushes == 1);
    AgxWin32AsahiSetSamplePositions(&e, n, 0x78u); assert(blitter_draw(&e) == 0x77u && e.flushes == 1);
  }
  return 0;
}
'''

# the clear of the driver's script around the clear of Mesa, on two batches
CLEAR = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include POSITIONS
#pragma clang diagnostic ignored "-Wunused-parameter" /* the clear of Mesa */
#define unlikely(x) (x)
#define UNREACHABLE(x) assert(!x)
#define PIPE_MAX_COLOR_BUFS 8
enum { PIPE_CLEAR_DEPTH = 1, PIPE_CLEAR_STENCIL = 2, PIPE_CLEAR_COLOR0 = 4, PIPE_CLEAR_COLOR = 0xff << 2, ASAHI_CLEAR = 0 };
union pipe_color_union { float f[4]; };
struct pipe_scissor_state { int unused; };
struct surface { int format; };
struct framebuffer { unsigned width, height; struct surface cbufs[8]; };
struct pool { int unused; };
struct agx_batch { struct agx_context *ctx; struct { unsigned nr_samples; } tilebuffer_layout; struct { uint32_t ppp_multisamplectl; } uniforms; bool initialized, submitted;
  struct framebuffer key; unsigned draws, draw, load, clear, resolve, clear_stencil; double clear_depth; uint64_t uploaded_clear_color[8]; struct pool pool; int entered; };
struct blitter_context { bool running; };
struct pipe_context { int unused; };
struct agx_context { struct pipe_context base; struct blitter_context *blitter; bool any_faults; struct agx_batch *batch, slots[8], sent[8]; unsigned used, samples; struct framebuffer framebuffer;
  uint32_t windows_sample_word; uint8_t windows_sample_count; bool windows_sample_used; };
static struct agx_context *agx_context(struct pipe_context *p) { return (struct agx_context *)p; }
static struct agx_batch *agx_get_batch(struct agx_context *ctx) {
  if (!ctx->batch) { assert(ctx->used < 8); ctx->batch = &ctx->slots[ctx->used++]; ctx->batch->ctx = ctx; ctx->batch->tilebuffer_layout.nr_samples = ctx->samples; }
  return ctx->batch; }
static void agx_flush_batch_for_reason(struct agx_context *ctx, struct agx_batch *batch, const char *reason) {
  (void)reason; assert(batch == ctx->batch); batch->submitted = true; ctx->sent[batch - ctx->slots] = *batch; ctx->batch = 0; }
static bool agx_render_condition_check(struct agx_context *ctx) { (void)ctx; return true; }
static int AgxWin32AsahiBatchEnter(struct agx_batch *b) { ++b->entered; return 1; }
static int AgxWin32AsahiBatchLeave(struct agx_batch *b) { return b->entered-- > 0; }
static union pipe_color_union util_clamp_color(int f, const union pipe_color_union *c) { (void)f; return *c; }
static uint64_t agx_pool_upload_aligned(struct pool *p, const void *d, size_t n, unsigned a) { (void)p; (void)d; (void)n; (void)a; return 1; }
static void agx_blitter_save(struct agx_context *c, struct blitter_context *b, int op) { (void)c; (void)b; (void)op; }
#define util_framebuffer_get_num_layers(f) ((void)(f), 1)
#define util_framebuffer_get_num_samples(f) ((void)(f), 4)
/* PRODUCTION */
static void agx_batch_init_state(struct agx_batch *batch) { if (batch->initialized) return; batch->initialized = true;
/* INIT */
}
static uint32_t draw(struct agx_context *ctx, unsigned planes) {
/* WRAPPER */
  struct agx_batch *batch = agx_get_batch(ctx); agx_batch_init_state(batch); ++batch->draws; batch->draw |= planes; return batch->uniforms.ppp_multisamplectl; }
static struct agx_context *drawn;
static void util_blitter_clear(struct blitter_context *b, unsigned w, unsigned h, unsigned l, unsigned buffers, const union pipe_color_union *c, double z, unsigned s, bool ms) {
  (void)w; (void)h; (void)l; (void)c; (void)z; (void)s; (void)ms; b->running = true; draw(drawn, buffers); b->running = false; }
/* CLEAR */
int main(void) {
  const union pipe_color_union color = {{0}};
  for (int other = 0; other < 2; ++other) {
    static struct agx_context zero; static struct blitter_context blitter;
    struct agx_context c = zero; c.blitter = &blitter; c.samples = 4; drawn = &c;
    AgxWin32AsahiSetSamplePositions(&c.base, 4, 0x11u); assert(draw(&c, PIPE_CLEAR_DEPTH) == 0x11u);
    if (other) AgxWin32AsahiSetSamplePositions(&c.base, 4, 0x22u);
    agx_clear(&c.base, PIPE_CLEAR_DEPTH | PIPE_CLEAR_STENCIL, 0, 0, 0, &color, 0.5, 0x5a);
    assert(!c.any_faults && c.batch && (c.batch->clear & PIPE_CLEAR_STENCIL) && c.batch->clear_stencil == 0x5a);
    /* other positions: the old batch ends first and both planes are cleared fast; the same: one batch as always */
    assert(c.used == (other ? 2u : 1u) && !!(c.batch->clear & PIPE_CLEAR_DEPTH) == other && c.batch->draws == (other ? 0u : 2u));
    assert(draw(&c, PIPE_CLEAR_DEPTH) == (other ? 0x22u : 0x11u) && c.used == (other ? 2u : 1u));
    for (unsigned i = 0; i < c.used; ++i) if (c.slots[i].submitted) assert(!memcmp(&c.slots[i], &c.sent[i], sizeof(c.sent[i]))); /* nothing after its end */
  }
  return 0;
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

    def production(self):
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
        helper = ''.join(re.search(name + r"='''(.*?)'''", script, re.S).group(1) for name in ('sample_count', 'sample_positions'))
        draw, clear = re.findall(r"wrapper=signature\+'''(\{.*?\n\})\n'''", script, re.S)[:2]
        call = re.search(r'   if \(unlikely\(ctx->windows_sample_used\)[^;]*;', draw).group(0)
        # after the legalization, which may end the batch, and before the bindings join it
        self.assertLess(draw.index('agx_legalize_xfb(ctx);'), draw.index(call))
        self.assertLess(draw.index(call), draw.index('bindings(ctx->windows_draw_bindings_data)'))
        setter = block((WINSYS / 'agx_win32_asahi_scene.c').read_text(), 'void AgxWin32AsahiSetSamplePositions(')
        return mesa, default + helper + setter, new, call, clear

    def test_a_batch_has_one_word_and_the_standard_one_by_default(self):
        _, code, new, call, _ = self.production()
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        step = block(owner, 'if (draw->SampleCount != owner->SampleCount')
        self.execute(BATCH.replace('/* OWNER */', step).replace('/* PRODUCTION */', code).replace('/* INIT */', new).replace('/* WRAPPER */', call), 'c', '-std=gnu11')

    def test_a_clear_never_writes_into_a_batch_that_has_ended(self):
        mesa, code, new, call, wrapper = self.production()
        stock = (mesa / 'src/gallium/drivers/asahi/agx_pipe.c').read_text()
        start = stock.index('static void\nagx_clear(struct pipe_context *pctx')
        body = stock[start:stock.index('\n}', start) + 3]
        signature = body[:body.index('{')]
        clear = body.replace('agx_clear(', 'agx_clear_windows_body(', 1) + signature + wrapper
        self.execute(CLEAR.replace('/* PRODUCTION */', code).replace('/* INIT */', new).replace('/* WRAPPER */', call)
                     .replace('/* CLEAR */', clear), 'c', '-std=gnu11')

    def test_the_tier_is_offered_by_the_switch_alone(self):
        ddi = DDI.read_text()
        self.assertEqual(ddi.count('->ProgrammableSamplePositionsTier'), 1)
        before = ddi[:ddi.index('->ProgrammableSamplePositionsTier')]
        self.assertIn('SamplePositionsEnabled()', before[before.rindex('if ('):])


if __name__ == '__main__':
    unittest.main()
