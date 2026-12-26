"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B-E (APPLE_AGX_D3D12_EXPAND_BEFORE=1) on the ONE-LAUNCH base (default on since 3065): a counted draw whose B-E pair is
in place launches its expansion from its own batch E. With ONE-LAUNCH, E is then the launcher whose open table later
counted draws of the SAME render batch R append to. Invariants, on the real agx_win32_stream_multi_append and the real
struct layout:
  1. R's four counted draws through E: the first opens E's table, draws 2..4 append to it (one dispatch in E, four
     params blocks, contiguous work-item ranges, grid = ceil(sum / 32));
  2. a draw of another render batch never appends to E's table (each render's stream is its own launch);
  3. anything encoded in E after the table's launch (another render's own launch) closes the table;
  4. the emit path picks E (`before`) as the launcher BEFORE the IE1a / PF1 alternatives, and ONE-LAUNCH appends with
     that launcher, so B-E and ONE-LAUNCH compose instead of ONE-LAUNCH reverting the draw to the folded Wb.
A planted append rule that drops the render-key clause must fail.
"""
import re
import unittest
from pathlib import Path

from test_apple_agx_pool_headroom import function
from test_rc88_pool_prefill import build_and_run

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
EMIT = WINSYS / 'agx_win32_indirect_stream_emit.h'
STREAM_H = WINSYS / 'agx_win32_indirect_stream.h'

HARNESS = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define PACKED __attribute__((packed))
@@MAX@@
@@STRUCT@@
struct agx_encoder { uint8_t *current; };
struct agx_batch {
  struct agx_encoder cdm;
  struct agx_win32_stream_multi *windows_stream_multi;
  const struct agx_batch *windows_stream_multi_render;
  const uint8_t *windows_stream_multi_end;
};
@@APPEND@@
static uint8_t cdm_e[256];
/* The emit path's table open (agx_win32_indirect_stream_emit.h, `if (one_launch)` after a failed append). */
static void open_table(struct agx_batch *launcher, struct agx_win32_stream_multi *m, const struct agx_batch *render,
                       uint64_t args, unsigned items) {
  memset(m, 0, sizeof(*m)); m->draws = 1u; m->base[1] = items; m->params[0] = args;
  m->grid[0] = (items + 31u) / 32u; m->grid[1] = m->grid[2] = 1u;
  launcher->cdm.current += 16;               /* the multi launch itself */
  launcher->windows_stream_multi = m;
  launcher->windows_stream_multi_render = render;
  launcher->windows_stream_multi_end = launcher->cdm.current;
}
int main(void) {
  struct agx_batch R, R2, E;
  memset(&R, 0, sizeof(R)); memset(&R2, 0, sizeof(R2)); memset(&E, 0, sizeof(E));
  struct agx_win32_stream_multi t, t2;
  E.cdm.current = cdm_e;
  /* 1: R's first counted draw (B-E pair in place, launcher = E) opens E's table; draws 2..4 append. */
  assert(!agx_win32_stream_multi_append(&E, &R, 0x1000, 40u));
  open_table(&E, &t, &R, 0x1000, 40u);
  assert(agx_win32_stream_multi_append(&E, &R, 0x2000, 33u));
  assert(agx_win32_stream_multi_append(&E, &R, 0x3000, 1u));
  assert(agx_win32_stream_multi_append(&E, &R, 0x4000, 64u));
  assert(t.draws == 4u && t.base[0] == 0u && t.base[1] == 40u && t.base[2] == 73u && t.base[3] == 74u &&
         t.base[4] == 138u && t.grid[0] == (138u + 31u) / 32u);
  assert(t.params[0] == 0x1000 && t.params[1] == 0x2000 && t.params[2] == 0x3000 && t.params[3] == 0x4000);
  /* 2: another render batch's draw does not join R's table in E. */
  assert(!agx_win32_stream_multi_append(&E, &R2, 0x5000, 8u));
  assert(t.draws == 4u);
  /* 3: R2's own launch is encoded in E: R's table is no longer the last thing in E's stream. */
  open_table(&E, &t2, &R2, 0x5000, 8u);
  assert(!agx_win32_stream_multi_append(&E, &R, 0x6000, 8u));
  assert(t.draws == 4u && t2.draws == 1u);
  assert(agx_win32_stream_multi_append(&E, &R2, 0x7000, 8u) && t2.draws == 2u);
  return 0;
}
'''


def harness(emit_text=None):
    emit = emit_text if emit_text is not None else EMIT.read_text()
    stream = STREAM_H.read_text()
    struct = re.search(r'struct agx_win32_stream_multi \{.*?\} PACKED;', stream, re.S).group(0)
    limit = re.search(r'^#define AGX_WIN32_STREAM_MULTI_MAX .*$', stream, re.M).group(0)
    append = function(emit, 'agx_win32_stream_multi_append')
    if not append.startswith('static'):  # the return type sits on the line above the name
        append = 'static bool\n' + append
    return (HARNESS.replace('@@MAX@@', limit).replace('@@STRUCT@@', struct)
            .replace('@@APPEND@@', append))


class ExpandBeforeOneLaunch(unittest.TestCase):
    def test_e_is_the_one_launch_launcher(self):
        build_and_run(self, harness())

    def test_planted_append_without_render_key_fails(self):
        planted = EMIT.read_text().replace('launcher->windows_stream_multi_render != render ||', '', 1)
        self.assertNotEqual(planted, EMIT.read_text())
        with self.assertRaises(Exception):
            build_and_run(self, harness(planted))

    def test_emit_picks_e_first_and_appends_with_it(self):
        t = EMIT.read_text()
        pick = t.index('struct agx_batch *before = agx_win32_before_linked(ctx, batch);')
        choice = t.index('struct agx_batch *expand = before ? before :', pick)
        self.assertLess(choice, t.index('agx_win32_expand_ahead_allowed(ctx) ? agx_win32_expand_linked(batch) :', choice))
        launcher = t.index('struct agx_batch *const launcher = expand ? expand : batch;', choice)
        self.assertLess(launcher, t.index('agx_win32_stream_multi_append(launcher, batch, args, items)', launcher))


if __name__ == '__main__':
    unittest.main()
