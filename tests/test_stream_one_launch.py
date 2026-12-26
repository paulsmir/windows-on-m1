"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
ONE-LAUNCH (gap review 2026-12-05; default ON since EXP3137 KIT-COMBO3 KEEP, APPLE_AGX_D3D12_STREAM_ONE_LAUNCH=0 exactly turns it off;
winsys/agx_win32_indirect_stream.{h,cl}, agx_win32_indirect_stream_emit.h): the counted draws of one pass each launch
their own expansion kernel (GravityMark: 4 for R5, 2 for R1, 1 for R3), and every launch has a fixed cost. With the
switch the draws that share a launcher share one dispatch: a table lists each draw's params block and its range of
work-items, and the launch reads its grid from the table so later draws can be appended. This test fails if:
- the multi-draw kernel's outputs for a set of draws (indexed and not, counted and not, with and without the bounded
  grid, with and without per-record parameters, capacity below the GPU count) differ in ANY byte - records,
  terminator, USC slots, untouched tails, guard bytes - from what the one-launch-per-draw kernel writes for the same
  params, or its feedback words differ (the production kernel runs on the host under ASan / UBSan, every work-item of
  the rounded-up grid, in reverse order);
- a work-item past the last draw, or a table with zero draws, writes anything;
- the existing kernel's compiled binary changes (the standing path must stay the hardware-validated code);
- the switch reader accepts anything but "1"; a draw is appended when something was encoded after the table's launch,
  for another render batch, or past the table's size; the table's grid is not the rounded-up group count; the batch
  fields are not reset for a new batch.
NOT covered here: the hardware (an indirect-grid launch of an internal kernel is new on this path); MSVC; that one
launch is cheaper than four (KIT prediction: C4 exact -0.05..-0.075 ms per frame).
"""
import hashlib
import json
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

from test_d3d10_shader_fields_init import ROOT, local_tree

WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
EMIT = WINSYS / 'agx_win32_indirect_stream_emit.h'
EXPAND = WINSYS / 'agx_win32_expand_ahead.h'
SCENE = WINSYS / 'agx_win32_asahi_scene.c'
OWNER = WINSYS / 'agx_d3d12_windows.cpp'
SCRIPT = ROOT / 'drivers/apple-agx/mesa/scripts/native-asahi-indirect-stream.py'
GENERATED = WINSYS / 'indirect-stream-generated/agx_win32_stream_shaders.c'
# sha256 of the one-launch-per-draw kernel's binary words as generated before this change (both G13 targets)
STANDING = {'libagx_win32_indirect_stream_0_g13g': 'f114002c9e93', 'libagx_win32_indirect_stream_0_g13x': 'fff93a52e273'}

PROGRAM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
typedef unsigned uint;
#define global
#define constant const
static struct { unsigned x; } cl_global_id;
#include "compiler/libcl/libcl.h"
#undef KERNEL
#define KERNEL(n) void
#define atomic_add(p,v) __atomic_fetch_add((p),(v),__ATOMIC_RELAXED)
#define atomic_max(p,v) __atomic_fetch_max((p),(v),__ATOMIC_RELAXED)
#include "agx_win32_indirect_stream.cl"
#undef NDEBUG
#include <assert.h>

/* CHECK: the harness's checks; assert() is compiled out by -DNDEBUG, which the build needs only because Mesa's pack
 * bounds asserts reject the host pointers this harness uses as GPU addresses */
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "CHECK FAILED line %d: %s\n", __LINE__, #x); abort(); } } while (0)
enum { DRAWS = 9, GUARD = 64 };   /* 9: one more than a table holds (AGX_WIN32_STREAM_MULTI_MAX) */
struct draw {
   unsigned indexed, limit, counted, uniform, threads, capacity;
   uint32_t value;
   uint32_t *out, *args; uint8_t *usc, tmpl[80];
   size_t out_bytes, usc_bytes;
   uint32_t feedback[AGX_WIN32_STREAM_FEEDBACK_WORDS + 1];
   struct agx_win32_stream_params p;
   unsigned items;
};
static const unsigned stride = 36, usc_stride = 128, usc_len = 80, patch = 16;

static void fill(struct draw *d, unsigned k) {
   unsigned slot = agx_win32_stream_record_bytes(d->indexed);
   d->out_bytes = (size_t)d->capacity * slot + AGX_VDM_STREAM_LINK_LENGTH + GUARD;
   d->usc_bytes = (size_t)usc_stride * d->capacity + GUARD;
   if (!d->out) { d->out = malloc(d->out_bytes); d->usc = malloc(d->usc_bytes); d->args = malloc(stride * d->limit + 64); }
   memset(d->out, 0xc0 + k, d->out_bytes); memset(d->usc, 0xa0 + k, d->usc_bytes);
   memset(d->tmpl, 0x12 + k, sizeof(d->tmpl));
   memset(d->feedback, 0, sizeof(d->feedback)); d->feedback[AGX_WIN32_STREAM_FEEDBACK_WORDS] = 0x5a5a5a5au;
   for (unsigned i = 0; i < d->limit; ++i) {
      uint32_t *a = (void *)((uint8_t *)d->args + i * stride + 12);
      a[0] = 3 + i + k; a[1] = 1 + (i + k) % 7; a[2] = 5 + i;
      a[3] = d->indexed ? (uint32_t)(-17 + (int)i) : 23 + i; a[4] = 61 + i + 3 * k;
   }
   d->p = (struct agx_win32_stream_params){
      .stream = (uintptr_t)d->out, .pipelines = (uintptr_t)d->usc, .continuation = 0x123456789cull + 0x100 * k,
      .usc_template = (uintptr_t)d->tmpl, .arguments = (uintptr_t)d->args + 12,
      .count = d->counted ? (uintptr_t)&d->value : 0, .index_buffer = 0x1234567800ull, .max_count = d->limit,
      .argument_stride = stride, .usc_bytes = usc_len, .usc_stride = usc_stride,
      .params_offset = d->uniform == UINT32_MAX ? UINT32_MAX : patch, .params_uniform = d->uniform,
      .params_data = agx_win32_stream_params_data(usc_len), .pipeline_base = 0x10000 + 0x4000 * k, .index_range = 4096,
      .index_size = d->indexed, .restart = 1, .topology = AGX_PRIMITIVE_TRIANGLE_STRIP,
      .vs_state = {0x4000002eu, 0x1111u + k, 0xdeadbeefu, 0x0808u, 0x2u, 0},
      .threads = d->threads, .capacity = d->capacity, .feedback = (uintptr_t)d->feedback,
   };
   d->items = d->threads ? d->threads : d->capacity + 1u;
}

int main(void) {
   /* indexed, MaxCount, counted, per-record uniform, bounded grid, capacity, GPU count */
   struct draw d[DRAWS] = {
      {4, 600, 1, 12, 0, 160, 150},            /* the GravityMark shape: count far below MaxCount */
      {0, 300, 1, UINT32_MAX, 0, 300, 7},      /* not indexed, no per-record parameters */
      {2, 500, 1, 12, 64, 200, 333},           /* bounded grid, GPU count above capacity (clamped, reported) */
      {4, 40, 0, 12, 0, 40, 0},                /* no count buffer: MaxCount records */
      {4, 100, 1, 12, 32, 100, 0},             /* GPU count zero: terminator only */
      {4, 80, 1, 12, 0, 80, 79},               /* count one below MaxCount */
      {0, 60, 1, UINT32_MAX, 0, 60, 60},       /* count = MaxCount, not indexed */
      {2, 120, 1, 12, 32, 120, 17},            /* short count, bounded grid */
      {4, 50, 1, 12, 0, 50, 3},                /* the ninth draw: a full table cannot take it */
   };
   uint8_t *ref_out[DRAWS], *ref_usc[DRAWS]; uint32_t ref_fb[DRAWS][AGX_WIN32_STREAM_FEEDBACK_WORDS + 1];
   /* reference: one launch per draw, every work-item of that launch's grid (rounded up to groups of 32), reversed */
   for (unsigned k = 0; k < DRAWS; ++k) {
      fill(&d[k], k);
      for (unsigned i = (d[k].items + 31u) / 32u * 32u; i-- > 0;) { cl_global_id.x = i; libagx_win32_indirect_stream(&d[k].p); }
      ref_out[k] = malloc(d[k].out_bytes); memcpy(ref_out[k], d[k].out, d[k].out_bytes);
      ref_usc[k] = malloc(d[k].usc_bytes); memcpy(ref_usc[k], d[k].usc, d[k].usc_bytes);
      memcpy(ref_fb[k], d[k].feedback, sizeof(ref_fb[k]));
   }
   /* one launch for all: the table as the emitter builds it, draw by draw */
   for (unsigned upto = 1; upto <= AGX_WIN32_STREAM_MULTI_MAX && upto <= DRAWS; ++upto) {
      struct agx_win32_stream_multi m; memset(&m, 0, sizeof(m)); m.grid[1] = m.grid[2] = 1;
      for (unsigned k = 0; k < DRAWS; ++k) fill(&d[k], k);
      for (unsigned k = 0; k < upto; ++k) {
         m.params[m.draws] = (uintptr_t)&d[k].p; m.base[m.draws + 1] = m.base[m.draws] + d[k].items; ++m.draws;
         m.grid[0] = (m.base[m.draws] + 31u) / 32u;
      }
      CHECK(m.grid[0] * 32u >= m.base[m.draws] && m.grid[0] * 32u - m.base[m.draws] < 32u);
      /* every work-item the hardware would start, and some beyond, in reverse order */
      for (unsigned i = m.grid[0] * 32u + 96u; i-- > 0;) { cl_global_id.x = i; libagx_win32_indirect_stream_multi(&m); }
      for (unsigned k = 0; k < DRAWS; ++k) {
         if (k < upto) {
            CHECK(!memcmp(d[k].out, ref_out[k], d[k].out_bytes));      /* records, terminator, tail, guard */
            CHECK(!memcmp(d[k].usc, ref_usc[k], d[k].usc_bytes));
            CHECK(!memcmp(d[k].feedback, ref_fb[k], sizeof(ref_fb[k])));
         } else {                                                       /* a draw not in the table is untouched */
            for (size_t j = 0; j < d[k].out_bytes; ++j) CHECK(((uint8_t *)d[k].out)[j] == (uint8_t)(0xc0 + k));
            for (size_t j = 0; j < d[k].usc_bytes; ++j) CHECK(d[k].usc[j] == (uint8_t)(0xa0 + k));
            CHECK(d[k].feedback[AGX_WIN32_STREAM_FEEDBACK_DISPATCHES] == 0);
         }
      }
   }
   /* an empty table and a table that claims more draws than it can hold write nothing / stay inside the table */
   { struct agx_win32_stream_multi m; memset(&m, 0, sizeof(m)); for (unsigned k = 0; k < DRAWS; ++k) fill(&d[k], k);
     for (unsigned i = 0; i < 256; ++i) { cl_global_id.x = i; libagx_win32_indirect_stream_multi(&m); }
     for (unsigned k = 0; k < DRAWS; ++k) CHECK(d[k].feedback[AGX_WIN32_STREAM_FEEDBACK_DISPATCHES] == 0 && ((uint8_t *)d[k].out)[0] == (uint8_t)(0xc0 + k));
     m.draws = 1000; for (unsigned i = 0; i < 256; ++i) { cl_global_id.x = i; libagx_win32_indirect_stream_multi(&m); } }
   /* nine counted draws in one pass: the emitter fills one table (eight draws, the append rule refuses the ninth at
    * AGX_WIN32_STREAM_MULTI_MAX) and opens a second table for the ninth, its own launch; every draw = its own-launch bytes */
   CHECK(DRAWS == AGX_WIN32_STREAM_MULTI_MAX + 1u);
   { struct agx_win32_stream_multi t[2]; memset(t, 0, sizeof(t));
     for (unsigned k = 0; k < DRAWS; ++k) fill(&d[k], k);
     for (unsigned k = 0; k < DRAWS; ++k) {
        struct agx_win32_stream_multi *m = &t[k < AGX_WIN32_STREAM_MULTI_MAX ? 0 : 1];
        m->grid[1] = m->grid[2] = 1;
        m->params[m->draws] = (uintptr_t)&d[k].p; m->base[m->draws + 1] = m->base[m->draws] + d[k].items; ++m->draws;
        m->grid[0] = (m->base[m->draws] + 31u) / 32u;
     }
     CHECK(t[0].draws == AGX_WIN32_STREAM_MULTI_MAX && t[1].draws == 1u);
     for (unsigned j = 0; j < 2; ++j)
        for (unsigned i = t[j].grid[0] * 32u + 96u; i-- > 0;) { cl_global_id.x = i; libagx_win32_indirect_stream_multi(&t[j]); }
     for (unsigned k = 0; k < DRAWS; ++k) {
        CHECK(!memcmp(d[k].out, ref_out[k], d[k].out_bytes));
        CHECK(!memcmp(d[k].usc, ref_usc[k], d[k].usc_bytes));
        CHECK(!memcmp(d[k].feedback, ref_fb[k], sizeof(ref_fb[k])));
     } }
   CHECK(sizeof(struct agx_win32_stream_multi) == 16 + 4 * (AGX_WIN32_STREAM_MULTI_MAX + 1) + 4 + 8 * AGX_WIN32_STREAM_MULTI_MAX);
   CHECK(__builtin_offsetof(struct agx_win32_stream_multi, grid) == 0);
   puts("ONE_LAUNCH_OK");
   return 0;
}
'''


class OneLaunchText(unittest.TestCase):
    def test_switch_and_append_rule(self):
        t = EMIT.read_text()
        self.assertIn('const char *value = getenv("APPLE_AGX_D3D12_STREAM_ONE_LAUNCH");\n'
                      '   return !(value && value[0] == \'0\' && !value[1]);', EXPAND.read_text())
        self.assertNotIn('getenv("APPLE_AGX_D3D12_STREAM_ONE_LAUNCH")', t)  # one reader
        rule = t[t.index('agx_win32_stream_multi_append(struct agx_batch *launcher'):]
        rule = rule[:rule.index('\n}\n')]
        for clause in ('!m ||', 'launcher->windows_stream_multi_render != render',
                       'launcher->windows_stream_multi_end != launcher->cdm.current',
                       'm->draws >= AGX_WIN32_STREAM_MULTI_MAX', 'items > UINT32_MAX - 31u - m->base[m->draws]'):
            self.assertIn(clause, rule)
        self.assertIn('m->grid[0] = (m->base[m->draws] + 31u) / 32u;', rule)
        # the standing launch is still there and is what runs with the switch off
        self.assertIn('      libagx_win32_indirect_stream(launcher, agx_1d(items),', t)  # inside the else branch
        self.assertIn('      libagx_win32_indirect_stream_multi(launcher, agx_grid_indirect(table.gpu),', t)
        self.assertIn('const unsigned items = params.threads ? params.threads : capacity + 1u;', t)
        # the table is recorded only after its launch was encoded, with the stream position right after it
        self.assertLess(t.index('libagx_win32_indirect_stream_multi(launcher'),
                        t.index('launcher->windows_stream_multi_end = launcher->cdm.current;'))

    def test_batch_fields_reset(self):
        s = SCRIPT.read_text()
        for line in ('   struct agx_win32_stream_multi *windows_stream_multi;', '   batch->windows_stream_multi = NULL;',
                     '   batch->windows_stream_multi_render = NULL;', '   batch->windows_stream_multi_end = NULL;'):
            self.assertIn(line, s)

    def test_standing_kernel_binary_unchanged(self):
        s = GENERATED.read_text()
        got = {m[1]: hashlib.sha256(re.sub(r'\s+', '', m[2]).encode()).hexdigest()[:12]
               for m in re.finditer(r'(?:static\s+)?const\s+\w+\s+(\w+)\[[^\]]*\]\s*=\s*\{(.*?)\};', s, re.S)}
        for name, digest in STANDING.items():
            self.assertEqual(got.get(name), digest, name)
        self.assertIn('libagx_win32_indirect_stream_multi_0_g13g', got)
        manifest = json.loads((GENERATED.parent / 'manifest.json').read_text())
        self.assertEqual(manifest['outputs']['agx_win32_stream_shaders.c'], hashlib.sha256(GENERATED.read_bytes()).hexdigest())
        for name in ('agx_win32_indirect_stream.cl', 'agx_win32_indirect_stream.h'):
            self.assertEqual(manifest['inputs'][name], hashlib.sha256((WINSYS / name).read_bytes()).hexdigest(), name)


class OneLaunchReceipt(unittest.TestCase):
    def test_counters_and_receipt(self):
        t = EMIT.read_text()
        # appended: counted where the draw joins a table; opened: only after the table's launch was encoded;
        # draws: every stream-path draw, switch on or off (after the common label)
        self.assertIn('      ++ctx->windows_one_launch_counts[AGX_WIN32_ONE_LAUNCH_APPENDED];\n      goto launched;', t)
        self.assertLess(t.index('libagx_win32_indirect_stream_multi(launcher'),
                        t.index('++ctx->windows_one_launch_counts[AGX_WIN32_ONE_LAUNCH_TABLES];'))
        self.assertIn('launched:\n   ++ctx->windows_one_launch_counts[AGX_WIN32_ONE_LAUNCH_DRAWS];', t)
        self.assertEqual(t.count('windows_one_launch_counts['), 3)
        self.assertIn('   unsigned windows_one_launch_counts[3];', SCRIPT.read_text())
        scene = SCENE.read_text()
        fn = scene[scene.index('int AgxWin32AsahiOneLaunchCounters('):]
        fn = fn[:fn.index('\n}\n')]
        self.assertIn('memset(ctx->windows_one_launch_counts,0,sizeof(ctx->windows_one_launch_counts));', fn)
        self.assertIn('out[AGX_WIN32_ONE_LAUNCH_COUNTS]=agx_win32_stream_one_launch() ? 1u : 0u;', fn)
        self.assertNotIn('fold_enabled', fn)  # printed with the fold and the switch off as well
        owner = OWNER.read_text()
        self.assertIn('AdmissionUmdDiagnostic(at_end ? "measure-d3d12-stream-one-launch-end" : "measure-d3d12-stream-one-launch", S_OK, values,', owner)
        self.assertIn('  owner_fold_receipt(owner);\n  owner_one_launch_receipt(owner, false);', owner)

    def test_end_receipt_at_owner_destroy(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        A run that never presents (the probe suite's fresh devices) printed no one-launch receipt, so no suite step could
        show that the append path ran. At owner destroy the counters since the last present are printed as
        measure-d3d12-stream-one-launch-end: after the final flush and retire (the counts are complete), before the owner
        closes, and only when a counter is nonzero (a run without stream draws prints nothing extra)."""
        owner = OWNER.read_text()
        fn = owner[owner.index('extern "C" HRESULT AgxD3d12OwnerDestroy('):]
        fn = fn[:fn.index('\n}\n')]
        call = fn.index('owner_one_launch_receipt(owner, true);')
        self.assertLess(fn.index('AgxWin32AsahiContextRetire(owner->Context, 5000u)'), call)
        self.assertLess(call, fn.index('owner->Backend.Closing = 1;'))
        rec = owner[owner.index('static void owner_one_launch_receipt(AGX_D3D12_OWNER *owner, bool at_end) {'):]
        rec = rec[:rec.index('\n}\n')]
        self.assertIn('if (at_end && !counts[0] && !counts[1] && !counts[2]) return;', rec)
        self.assertEqual(owner.count('owner_one_launch_receipt(owner, '), 2)


class OneLaunchKernel(unittest.TestCase):
    def test_one_launch_writes_the_same_bytes(self):
        mesa = local_tree('reference', 'mesa')
        build = local_tree('accelerated-desktop-ad03', 'mesa-build')
        if mesa is None or build is None:
            raise unittest.SkipTest('host Mesa trees not available')
        with tempfile.TemporaryDirectory() as td:
            p = Path(td)
            (p / 'test.c').write_text(PROGRAM)
            cmd = ['clang', '-std=c11', '-Werror', '-Wno-unused-function', '-Wno-c23-extensions',
                   '-fsanitize=address,undefined', '-DNDEBUG', '-Dstatic_assert=_Static_assert', '-DHAVE___BUILTIN_CLZ',
                   '-DHAVE_STRUCT_TIMESPEC', '-DHAVE_PTHREAD', '-I' + str(WINSYS), '-I' + str(mesa / 'src'),
                   '-I' + str(mesa / 'include'), '-I' + str(build / 'src'), '-I' + str(mesa / 'src/asahi/libagx'),
                   '-I' + str(build / 'src/asahi/genxml'), str(p / 'test.c'), '-o', str(p / 'test')]
            r = subprocess.run(cmd, capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            r = subprocess.run([str(p / 'test')], capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stderr[-2000:])
            self.assertIn('ONE_LAUNCH_OK', r.stdout)


if __name__ == '__main__':
    unittest.main()
