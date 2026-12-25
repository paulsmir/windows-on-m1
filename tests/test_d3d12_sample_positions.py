"""Programmable sample positions, with the real code.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
- With the standard positions PPP_MULTISAMPLECTL of every batch stays Asahi's
  own word and no batch ends early (GravityMark never calls
  SetSamplePositions).
- The word is one per render pass: a draw with other positions that joined a
  batch with draws would move the samples of those draws, and a word that
  stays after (0, 0, NULL) would move those of every later draw.
- The D3D position is counted from the pixel centre, y in the high nibble.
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
        owner = (WINSYS / 'agx_d3d12_windows.cpp').read_text()
        step = block(owner, 'if (draw->SampleCount != owner->SampleCount')
        self.execute(BATCH.replace('/* OWNER */', step).replace('/* PRODUCTION */', default + helper + setter).replace('/* INIT */', new).replace('/* WRAPPER */', call), 'c', '-std=gnu11')

    def test_the_tier_is_offered_by_the_switch_alone(self):
        ddi = DDI.read_text()
        self.assertEqual(ddi.count('->ProgrammableSamplePositionsTier'), 1)
        before = ddi[:ddi.index('->ProgrammableSamplePositionsTier')]
        self.assertIn('SamplePositionsEnabled()', before[before.rindex('if ('):])


if __name__ == '__main__':
    unittest.main()
