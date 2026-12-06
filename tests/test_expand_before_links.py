"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
B-E (APPLE_AGX_D3D12_EXPAND_BEFORE=1): a counted draw's expansion kernels run in their own batch E ahead of the open
compute batch Wb, which is sealed for the render R WITHOUT kernels and WITHOUT fold marks (MARK_SEAL). The real
agx_win32_expand_ahead.h helpers run here against a minimal batch model whose agx_flush_batch, like the projected one,
calls agx_win32_expand_flush_first first. Invariants:
  1. flushing R submits E, then Wb, then R (the GPU order C2, R3, E, C4, R5);
  2. Wb flushed first by another cause drops the seal (fold_drop): R then submits E, then R, and Wb is not flushed twice;
  3. Wb is application work: at its own flush it is never reset, although it names R as owner and has no dispatches;
  4. a reset of R aborts E (driver work) and only unlinks Wb (kept, unsubmitted, unsealed);
  5. MARK_SEAL is not a fold mark for the D3D12 owner (agx_win32_fold_kind 0), but Wb's rc105 scan skips R
     (agx_win32_fold_follows) and R's hazard flushes on Wb stay deferred (agx_win32_fold_defers);
  6. no recursion: the links are cleared before E is flushed, so an rc105 flush of R from inside E's flush submits R
     without re-entering E or Wb (that order inversion is excluded before entry; see the case's comment).
A planted header without the seal flush, and one whose MARK_SEAL check is removed from the flush-first reset guard, must
both fail.
"""
import unittest
from pathlib import Path

from test_ov2_no_hazard_lead import build_run

ROOT = Path(__file__).resolve().parents[1]
WINSYS = ROOT / 'drivers/apple-agx/mesa/winsys'
HEADER = WINSYS / 'agx_win32_expand_ahead.h'

MODEL = r'''
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#define AGX_MAX_BATCHES 8
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
struct agx_query;
struct pipe_resource;
struct agx_batch {
   const char *name;
   int active, submitted, resets, draws;
   struct agx_batch *windows_expand, *windows_expand_owner, *windows_expand_seal;
   unsigned windows_expand_dispatches;
   bool windows_expand_fold;
   unsigned windows_fold_marks, windows_fold_cause;
   int rc105_writer; /* index into B[] of an open writer of a BO it uses, or -1 */
};
struct agx_context {
   int any_faults;
   void *cond_query;
   unsigned active_queries;
   struct agx_query *pipeline_statistics[11];
   unsigned windows_fold_counts[20];
};
static char order[64];
static struct agx_batch B[4];
static bool agx_batch_is_active(const struct agx_batch *b) { return b->active; }
static bool agx_batch_is_submitted(const struct agx_batch *b) { return b->submitted; }
static void agx_batch_reset(struct agx_context *ctx, struct agx_batch *b) { (void)ctx; b->active = 0; ++b->resets; }
static void AgxWin32PerfNote(const char *s) { (void)s; }
void AgxWin32AsahiMarkContextFault(struct agx_context *ctx, unsigned v) { (void)v; ctx->any_faults = 1; }
static void agx_flush_batch(struct agx_context *ctx, struct agx_batch *b);
static void agx_flush_batch_for_reason(struct agx_context *ctx, struct agx_batch *b, const char *r) { (void)r; agx_flush_batch(ctx, b); }
#include "agx_win32_expand_ahead.h"
struct agx_batch *agx_win32_fold_compute(struct agx_context *ctx) { (void)ctx; return NULL; }
void agx_win32_fold_adopt(struct agx_batch *wb, struct agx_batch *render) { (void)wb; (void)render; }
static void agx_flush_batch(struct agx_context *ctx, struct agx_batch *b) {
   if (!b->active || b->submitted) return;
   if (agx_win32_expand_flush_first(ctx, b)) return;
   if (b->rc105_writer >= 0) {
      struct agx_batch *w = &B[b->rc105_writer];
      if (w->active && !w->submitted && !agx_win32_fold_follows(b, w)) agx_flush_batch(ctx, w);
   }
   if (!b->active || b->submitted) return;
   b->submitted = 1; b->active = 0; /* a submitted batch leaves the active set */
   strncat(order, b->name, sizeof(order) - strlen(order) - 1);
}
static struct agx_context ctx;
/* R = B[0], E = B[1], Wb = B[2], other = B[3]: the B-E pair as agx_win32_before_prepare leaves it */
static void setup(void) {
   memset(B, 0, sizeof(B)); memset(&ctx, 0, sizeof(ctx)); order[0] = 0;
   const char *n[4] = {"R", "E", "W", "O"};
   for (int i = 0; i < 4; ++i) { B[i].name = n[i]; B[i].active = 1; B[i].rc105_writer = -1; }
   struct agx_batch *r = &B[0], *e = &B[1], *w = &B[2];
   e->windows_expand_owner = r; r->windows_expand = e; e->windows_expand_dispatches = 1;
   w->windows_expand_fold = true; w->windows_expand_owner = r; w->windows_fold_marks |= AGX_WIN32_FOLD_MARK_SEAL;
   r->windows_expand_seal = w;
}
int main(void) {
   setup(); agx_flush_batch(&ctx, &B[0]);
   printf("1 %s faults=%d\n", order, ctx.any_faults);
   setup(); agx_win32_fold_cause(&B[2], AGX_WIN32_FOLD_CAUSE_HAZARD); agx_flush_batch(&ctx, &B[2]);
   agx_flush_batch(&ctx, &B[0]);
   printf("2 %s seal=%d wresets=%d hazard_counted=%u\n", order, B[0].windows_expand_seal != NULL, B[2].resets,
          ctx.windows_fold_counts[AGX_WIN32_FOLD_CAUSED + AGX_WIN32_FOLD_CAUSE_HAZARD]);
   setup(); agx_win32_expand_cleanup(&ctx, &B[0]);
   printf("4 eresets=%d eactive=%d wactive=%d wsubmitted=%d wfold=%d wowner=%d\n", B[1].resets, B[1].active, B[2].active,
          B[2].submitted, B[2].windows_expand_fold, B[2].windows_expand_owner != NULL);
   setup();
   printf("5 kind=%u follows=%d defers=%d other=%d\n", agx_win32_fold_kind(&B[2]), agx_win32_fold_follows(&B[2], &B[0]),
          agx_win32_fold_defers(&ctx, &B[2], &B[0], AGX_WIN32_FOLD_CAUSE_HAZARD),
          agx_win32_fold_defers(&ctx, &B[2], &B[3], AGX_WIN32_FOLD_CAUSE_HAZARD));
   setup(); B[1].rc105_writer = 0; agx_flush_batch(&ctx, &B[0]);
   printf("6 %s eresets=%d\n", order, B[1].resets);
   return 0;
}
'''


def run(header_text=None):
    import tempfile
    with tempfile.TemporaryDirectory(prefix='be-') as tmp:
        inc = Path(tmp)
        (inc / 'agx_win32_expand_ahead.h').write_text(header_text if header_text is not None else HEADER.read_text())
        r = build_run(MODEL, [], [inc])
        return r


class ExpandBeforeLinks(unittest.TestCase):
    def test_link_state_machine(self):
        r = run()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(r.stdout.splitlines(), [
            '1 EWR faults=0',                                  # E, then Wb, then R
            '2 WER seal=0 wresets=0 hazard_counted=1',         # Wb first by a hazard: seal dropped, never reset
            '4 eresets=1 eactive=0 wactive=1 wsubmitted=0 wfold=0 wowner=0',  # E aborted, Wb only unlinked
            '5 kind=0 follows=1 defers=1 other=0',             # not FOLDED for the owner; rc105 skip; R's hazards deferred
            # an rc105 flush of R from inside E's flush: no re-entry (E, Wb, R each once, E not reset), but R runs
            # before E. That inversion is excluded upstream: agx_win32_stream_flush_inputs flushes every writer of
            # E's inputs before entry, E's outputs are fresh, and Asahi records query writers per batch
            # (writer_generation), not in ctx->writer, so R and Wb are never rc105 writers of E.
            '6 REW eresets=0',
        ])

    def test_planted_headers_fail(self):
        h = HEADER.read_text()
        no_seal_flush = h.replace('      seal->windows_fold_cause = AGX_WIN32_FOLD_CAUSE_RENDER;\n      agx_flush_batch(ctx, seal);',
                                  '      seal->windows_fold_cause = AGX_WIN32_FOLD_CAUSE_RENDER;')
        self.assertNotEqual(no_seal_flush, h)
        no_seal_guard = h.replace('   if (batch->windows_fold_marks & (AGX_WIN32_FOLD_MARK_COMPUTE | AGX_WIN32_FOLD_MARK_SEAL)) {',
                                  '   if (batch->windows_fold_marks & AGX_WIN32_FOLD_MARK_COMPUTE) {')
        self.assertNotEqual(no_seal_guard, h)
        seal_is_fold = h.replace('return batch->windows_fold_marks & ~AGX_WIN32_FOLD_MARK_SEAL ? AGX_WIN32_FOLD_KIND_FLAG : 0u;',
                                 'return batch->windows_fold_marks ? AGX_WIN32_FOLD_KIND_FLAG : 0u;')
        self.assertNotEqual(seal_is_fold, h)
        good = run().stdout
        for name, text in (('no seal flush', no_seal_flush), ('no seal guard', no_seal_guard), ('seal is fold', seal_is_fold)):
            r = run(text)
            self.assertNotEqual(r.stdout, good, name)


if __name__ == '__main__':
    unittest.main()
