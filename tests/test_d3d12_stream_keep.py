"""APPLE_AGX_D3D12_STREAM_KEEP=1: oversized GPU stream outputs stay retained.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3268 (eight logged runs): when the first GPU count arrives, one draw gives back
every MaxCount-sized warm-up output, about 112 MiB, and stands still for 46 to
54 ms. The switch keeps them. On the projected production path (as rc89: real
agx_pool, batch init/cleanup, retention and the emitter's allocation code):
- the capacity change releases nothing and creates nothing (MaxCount 120000);
- an output is never handed to a draw while in flight, and always holds the
  draw's records;
- at most 128 MiB per kind of oversized spares are held, the rest goes back;
- a kept output never costs a current one its place: when the slots or the
  bytes run out the kept one goes, and the steady window creates nothing;
- a growth of the capacity still works, and context destruction releases
  every output exactly once;
- "1" turns it on and "0" off, an unset or other word is the default the source
  declares, and without it the outputs go back as before.
"""
import unittest
from test_dxbc_to_nir import switch_default
from test_rc71_stream_scratch import run_stream_harness
from test_d3d12_rc89_stream_capacity import MAIN


def once(text, old, new):
    assert text.count(old) == 1, (text.count(old), old)
    return text.replace(old, new)


def keep_main(value, max_count, checks):
    main = MAIN.replace('@@MAX@@', str(max_count)).replace('@@SMALL@@', str(max_count))
    main = once(main, 'int main(void) {', '''int main(void) {
  unsigned change_released = ~0u, change_created = ~0u, steady_released = 0, over_max = 0;''')
    word = ('unsetenv("APPLE_AGX_D3D12_STREAM_KEEP");' if value is None else
            'setenv("APPLE_AGX_D3D12_STREAM_KEEP", "%s", 1);' % value)
    main = once(main, '  /* No feedback BO', '  ' + word + '\n  /* No feedback BO')
    main = once(main, 'before_created = created;', 'before_created = created, before_released = winsys_releases;')
    main = once(main, '        assert(!vb->busy && !ub->busy);',
                '        assert(!vb->busy && !ub->busy);\n'
                '        if (ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_MIB] > over_max)\n'
                '          over_max = (unsigned)ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_MIB];\n'
                '        assert(vb->size >= (unsigned long long)last_capacity * 44u && ub->size >= (unsigned long long)last_capacity * 128u);')
    main = once(main, '    if (f == FRAME_LAG - 1u) full_window', '''    /* the frame whose cleanup delivered the first GPU count */
    if (f == FRAME_LAG + 1u) { change_released = winsys_releases - before_released; change_created = created - before_created; }
    if (f > 2u * FRAME_LAG + 2u && f < OVERFLOW_FRAME) steady_released += winsys_releases - before_released;
    if (f == FRAME_LAG - 1u) full_window''')
    main = once(main, '''  assert(steady_window <= FRAME_LAG * (7ull * 1 + 6ull * 2 + 3ull) * 1048576ull);
  assert(steady_window * 3u < full_window);
''', '''  printf("KEEP released=%u created=%u steady_released=%u over_MiB=%u dropped=%llu\\n", change_released, change_created,
         steady_released, over_max, ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_DROPPED]);
''' + checks)
    return main


ON = '''  assert(over_max <= 2 * (AGX_WIN32_STREAM_SPARE_BYTES >> 20) && over_max > 0 && steady_released == 0);
  assert(ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_FAILED] == 0);
'''


OFF = '''  assert(change_released > 0 && over_max == 0);
  for (unsigned i = 0; i < 4; ++i) assert(ctx.windows_stream_keep_counts[i] == 0);
  assert(steady_window * 3u < full_window);
'''


class StreamKeep(unittest.TestCase):
    def run_case(self, value, max_count, checks):
        out = run_stream_harness(self, max_count, defines=('RC89_CAPACITY',),
                                 main=keep_main(value, max_count, checks))
        print(next(l for l in out.splitlines() if l.startswith('KEEP ')))

    def test_capacity_change_costs_no_release(self):
        """60000: the whole warm-up window fits the bound."""
        self.run_case('1', 60000, ON + '  assert(change_released == 0 && change_created == 0);\n')

    def test_bound_holds_at_larger_max_counts(self):
        for max_count in (120000, 240000):
            with self.subTest(max_count=max_count):
                self.run_case('1', max_count, ON)

    def test_zero_is_off_and_other_words_are_the_declared_default(self):
        self.run_case('0', 60000, OFF)
        default = ON if switch_default('drivers/apple-agx/mesa/winsys/agx_win32_stream_scratch.h',
                                       'APPLE_AGX_D3D12_STREAM_KEEP') else OFF
        for value in (None, '', '10', '00', '2'):
            with self.subTest(value=value):
                self.run_case(value, 60000, default)

    def test_current_outputs_win_over_kept_ones(self):
        """More current outputs in flight than slots are left beside the kept
        ones: the kept ones must go, not the current ones (else every frame
        releases and creates outputs again)."""
        main = r'''
#define N 16u
int main(void) {
  setenv("APPLE_AGX_D3D12_STREAM_KEEP", "1", 1);
  static struct agx_context ctx; ctx.base.screen = &device;
  static struct agx_batch warm, work[2];
  struct agx_bo *vb, *ub;
  agx_win32_stream_feedback_ensure(&ctx);
  uint32_t *w = (uint32_t *)ctx.windows_stream_feedback->cpu;
  warm.ctx = &ctx; batch_init(&warm);
  for (unsigned i = 0; i < 6; ++i) stream_draw(&warm, 120000u, 44u, 0x808u, 128u, &vb, &ub);
  w[AGX_WIN32_STREAM_FB_DISPATCHES] = 1; w[AGX_WIN32_STREAM_FB_MAX_COUNT] = 150;
  batch_cleanup(&ctx, &warm);
  assert(ctx.windows_stream_want == AGX_WIN32_STREAM_CAPACITY_FLOOR && winsys_releases == 0);
  unsigned late = 0;
  for (unsigned f = 0; f < 40; ++f) {
    const unsigned before = created, released = winsys_releases;
    struct agx_batch *b = &work[f & 1];
    static struct agx_bo *used[N];
    b->ctx = &ctx; batch_init(b);
    for (unsigned i = 0; i < N; ++i) {
      stream_draw(b, 120000u, 44u, 0x808u, 128u, &vb, &ub);
      for (unsigned j = 0; j < i; ++j) assert(used[j] != ub);
      used[i] = ub;
    }
    batch_cleanup(&ctx, b);
    if (f > 2) late += created - before + winsys_releases - released;
  }
  printf("KEEP late=%u dropped=%llu\n", late, ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_DROPPED]);
  assert(late == 0);
  /* now 24 at once: the 16 slots fill with current outputs */
  for (unsigned f = 0; f < 3; ++f) {
    struct agx_batch *b = &work[f & 1];
    b->ctx = &ctx; batch_init(b);
    for (unsigned i = 0; i < 24; ++i) stream_draw(b, 120000u, 44u, 0x808u, 128u, &vb, &ub);
    batch_cleanup(&ctx, b);
  }
  for (unsigned k = 0; k < 2; ++k)
    for (unsigned i = 0; i < AGX_WIN32_STREAM_SPARES; ++i)
      assert(ctx.windows_stream_spare[k][i] &&
             !agx_win32_stream_oversized(ctx.windows_stream_spare[k][i]->size, ctx.windows_stream_request_max[k]));
  assert(ctx.windows_stream_keep_counts[AGX_WIN32_STREAM_KEEP_DROPPED] == 12);
  @@FINI@@
  unsigned live = 0;
  for (unsigned i = 0; i < created; ++i) live += bos[i]->refcnt != 0;
  assert(live == 0 && winsys_releases == created);
  for (unsigned i = 0; i < created; ++i) { free(bos[i]->cpu); free(bos[i]); }
  puts("RC71 stream scratch: PASS");
  return 0;
}
'''
        out = run_stream_harness(self, defines=('RC89_CAPACITY',), main=main)
        print(next(l for l in out.splitlines() if l.startswith('KEEP ')))


if __name__ == '__main__':
    unittest.main()
