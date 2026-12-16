"""P1 lease reclaim (PORTAL2-SCENE-QUOTA-DESIGN-2026-12-16; architect 2026-12-16).

Real bug this catches: Portal 2 at 2560x1600 had its 12th private-scene ACQUIRE of a frame
refused by the KMD's 246-unit per-process quota (Wom1G3PrivateAcquireFailure: branch 11,
11 scenes, 0 release-requested, no job in flight). The earlier submissions of the flush had
finished on the GPU, but their leases return only when the UMD polls them, and nothing
polled between back-to-back submits.

The quota model: the KMD manager holds 66 units, each scene 16 units, and the limit is 246.
The UMD has a 16-submission window, and each submitted batch holds its lease until it retires.
- c7cac03a6 (one ACQUIRE per submit; checked on that revision's source below) is refused at
  the 12th submit of a burst whose earlier jobs are complete. That is the RED case.
- P1 (agx_win32_lease_acquire) is GREEN.

Planted defects are checked by the mutation fixture in the same harness: newest-first sweep,
blocking sweep, unbounded wait, a missing retry, and a refusal after the last wait not
returning the original failure.
"""
import pathlib
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]
WINSYS = ROOT / "drivers" / "apple-agx" / "mesa" / "winsys"
HEADER = (WINSYS / "agx_win32_lease_reclaim.h").read_text()
BATCH = (WINSYS / "agx_win32_gpuva_batch.c").read_text()
OWNER = (WINSYS / "agx_d3d12_windows.cpp").read_text()

HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "agx_win32_lease_reclaim.h"
int AgxWin32AsahiLeaseReclaimWords(const unsigned add[4], unsigned out[4]) { (void)add; (void)out; return 1; }

#define QUOTA 246u
#define MANAGER 66u
#define SCENE 16u
#define WINDOW 16u
typedef struct {
  uint64_t fence[64]; int done[64]; unsigned count;   /* older submissions, oldest first */
  unsigned used, acquires, retire_calls, blocking_retires, sweep_order_bad;
  uint64_t last_retired; int gpu_slow; int refuse_all; int wait_fails; int sticky;
  uint64_t next_fence;
} M;
static unsigned m_count(void *c) { return ((M *)c)->count; }
static uint64_t m_fence(void *c, unsigned i) { return ((M *)c)->fence[i]; }
static int m_complete(void *c, uint64_t f) {
  M *m = c; for (unsigned i = 0; i < m->count; ++i) if (m->fence[i] == f) return m->done[i]; return 0; }
static int m_retire(void *c, uint64_t f, unsigned timeout) {
  M *m = c; unsigned i;
  ++m->retire_calls;
  for (i = 0; i < m->count && m->fence[i] != f; ++i) {}
  if (i == m->count) return 0;
  if (m->sticky) return 1;              /* reports retired, entry stays (must still terminate) */
  if (!m->done[i]) {
    if (!timeout) return 0;
    ++m->blocking_retires;
    if (m->wait_fails) return 0;
    m->done[i] = 1;                      /* the wait lets the GPU finish it */
  }
  if (i != 0) ++m->sweep_order_bad;      /* the GPU completes in order: always the oldest */
  if (f < m->last_retired) ++m->sweep_order_bad;
  m->last_retired = f;
  memmove(&m->fence[i], &m->fence[i + 1], (m->count - i - 1) * sizeof(m->fence[0]));
  memmove(&m->done[i], &m->done[i + 1], (m->count - i - 1) * sizeof(m->done[0]));
  --m->count; m->used -= SCENE;          /* its lease returns */
  return 1;
}
static int m_acquire(void *c) {
  M *m = c; ++m->acquires;
  if (m->refuse_all || m->used + SCENE > QUOTA) return 0;
  m->used += SCENE; return 1;
}
/* One submit: acquire (P1 or the c7cac03a6 single call), then the batch joins the older list. */
static int submit(M *m, int enabled, unsigned stats[4]) {
  AGX_WIN32_LEASE_RECLAIM_OPS ops = {m, m_count, m_fence, m_complete, m_retire, m_acquire};
  if (!agx_win32_lease_acquire(&ops, enabled, stats)) return 0;
  if (m->count == WINDOW - 1u) { assert(m_retire(m, m->fence[0], 1000)); }   /* retire_held */
  m->fence[m->count] = ++m->next_fence; m->done[m->count] = !m->gpu_slow; ++m->count;
  return 1;
}
static unsigned burst(int enabled, int gpu_slow, unsigned n, unsigned stats[4], M *out) {
  M m; memset(&m, 0, sizeof(m)); m.used = MANAGER; m.gpu_slow = gpu_slow;
  unsigned ok = 0;
  for (unsigned i = 0; i < n; ++i) { if (!submit(&m, enabled, stats)) break; ++ok; }
  if (out) *out = m;
  return ok;
}
int main(void) {
  unsigned s[4] = {0};
  M m;
  /* RED (c7cac03a6 = one ACQUIRE): the 12th submit of a 14-batch flush is refused, 11 leased. */
  assert(burst(0, 0, 14, NULL, &m) == 11 && m.count == 11 && m.used == MANAGER + 11u * SCENE);
  printf("TODAY refused_at %u held %u used %u\n", 12u, m.count, m.used);
  /* GREEN: P1 retires the completed older submissions first; no refusal at all. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 0, 14, s, &m) == 14 && s[1] == 0 && m.blocking_retires == 0 && m.sweep_order_bad == 0);
  /* 40 frames' worth of submits, GPU on time: never a refusal. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 0, 200, s, &m) == 200 && s[1] == 0);
  /* GPU slow (nothing completes by itself): the refusal waits for the oldest, then succeeds. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 1, 14, s, &m) == 14 && s[1] >= 1 && s[2] >= 1 && s[3] >= 1 && m.sweep_order_bad == 0);
  /* Bounded: a KMD that refuses for another reason fails after at most one wait per older submission. */
  memset(&m, 0, sizeof(m)); m.used = MANAGER; m.refuse_all = 1; m.gpu_slow = 1;
  for (unsigned i = 0; i < 5; ++i) { m.fence[i] = i + 1; m.done[i] = 0; } m.count = 5;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    memset(s, 0, sizeof(s));
    assert(!agx_win32_lease_acquire(&ops, 1, s));
    assert(m.acquires == 1u + 5u && s[1] == 1 && s[2] == 5 && m.count == 0);
  }
  /* A retire that reports success but leaves the entry: the waits stay bounded by the older count. */
  memset(&m, 0, sizeof(m)); m.used = QUOTA; m.sticky = 1;
  for (unsigned i = 0; i < 4; ++i) { m.fence[i] = i + 1; m.done[i] = 0; } m.count = 4;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    memset(s, 0, sizeof(s));
    assert(!agx_win32_lease_acquire(&ops, 1, s) && s[2] == 4 && m.acquires == 1u + 4u);
  }
  /* No older submission: exactly one ACQUIRE, the original failure. */
  memset(&m, 0, sizeof(m)); m.used = QUOTA;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    assert(!agx_win32_lease_acquire(&ops, 1, NULL) && m.acquires == 1 && m.retire_calls == 0);
  }
  /* A wait that does not retire stops the loop and returns the failure (no spin). */
  memset(&m, 0, sizeof(m)); m.used = QUOTA; m.wait_fails = 1;
  for (unsigned i = 0; i < 3; ++i) { m.fence[i] = i + 1; m.done[i] = 0; } m.count = 3;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    assert(!agx_win32_lease_acquire(&ops, 1, NULL) && m.acquires == 1 && m.blocking_retires == 1);
  }
  /* The sweep is non-blocking and stops at the first running submission. */
  memset(&m, 0, sizeof(m)); m.used = MANAGER;
  m.fence[0] = 1; m.done[0] = 1; m.fence[1] = 2; m.done[1] = 0; m.fence[2] = 3; m.done[2] = 1; m.count = 3;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    assert(agx_win32_lease_sweep(&ops) == 1 && m.blocking_retires == 0 && m.count == 2 && m.fence[0] == 2);
  }
  /* Off: exactly one ACQUIRE, no retire. */
  memset(&m, 0, sizeof(m)); m.used = MANAGER; m.fence[0] = 1; m.done[0] = 1; m.count = 1;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_retire, m_acquire};
    assert(agx_win32_lease_acquire(&ops, 0, NULL) && m.acquires == 1 && m.retire_calls == 0);
  }
  puts("LEASE_RECLAIM_OK");
  return 0;
}
"""

MUTATIONS = {
    "sweep never stops at a running submission (blocking sweep)":
        ("if (!ops->complete(ops->ctx, f) || !ops->retire(ops->ctx, f, 0))",
         "if (!ops->retire(ops->ctx, f, AGX_WIN32_LEASE_RECLAIM_WAIT_MS))"),
    "sweep newest first":
        ("const uint64_t f = ops->fence(ops->ctx, 0);",
         "const uint64_t f = ops->fence(ops->ctx, ops->count(ops->ctx) - 1u);"),
    "no sweep before the ACQUIRE":
        ("const unsigned pre = agx_win32_lease_sweep(ops);", "const unsigned pre = 0;"),
    "no retry after the wait":
        ("      if (ops->acquire(ops->ctx))\n         return 1;\n   }",
         "      (void)0;\n   }"),
    "unbounded wait loop":
        ("for (waits = ops->count(ops->ctx); waits; --waits) {", "for (waits = 1; waits; ) {"),
    "a failed wait keeps looping":
        ("if (!ops->retire(ops->ctx, ops->fence(ops->ctx, 0), AGX_WIN32_LEASE_RECLAIM_WAIT_MS))\n         break;",
         "if (!ops->retire(ops->ctx, ops->fence(ops->ctx, 0), AGX_WIN32_LEASE_RECLAIM_WAIT_MS))\n         continue;"),
    "success reported after the last failed retry":
        ("   }\n   return 0;\n}", "   }\n   return 1;\n}"),
    "switch ignored":
        ("   if (!enabled)\n      return ops->acquire(ops->ctx);", "   (void)enabled;"),
}


def run_harness(header_text):
    with tempfile.TemporaryDirectory() as tmp:
        tmp = pathlib.Path(tmp)
        (tmp / "agx_win32_lease_reclaim.h").write_text(header_text)
        (tmp / "h.c").write_text(HARNESS)
        build = subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-UNDEBUG",
                                "-fsanitize=address,undefined", "-I", str(tmp), str(tmp / "h.c"),
                                "-o", str(tmp / "h")], capture_output=True, text=True)
        if build.returncode:
            return None, build.stderr
        try:
            out = subprocess.run([str(tmp / "h")], capture_output=True, text=True, timeout=10)
        except subprocess.TimeoutExpired:
            return 124, "timeout"
        return out.returncode, out.stdout + out.stderr


def function(source, head):
    start = source.index(head)
    brace = source.index("{", source.index(")", start))
    depth, index = 1, brace + 1
    while depth:
        depth += {"{": 1, "}": -1}.get(source[index], 0)
        index += 1
    return source[start:index]


class LeaseReclaimModelTests(unittest.TestCase):
    def test_quota_model_today_red_p1_green(self):
        rc, out = run_harness(HEADER)
        self.assertEqual(rc, 0, out)
        self.assertIn("TODAY refused_at 12 held 11", out)
        self.assertIn("LEASE_RECLAIM_OK", out)

    def test_planted_defects_fail(self):
        for name, (old, new) in MUTATIONS.items():
            self.assertEqual(HEADER.count(old), 1, name)
            rc, out = run_harness(HEADER.replace(old, new))
            self.assertNotEqual(rc, 0, "planted defect survived: %s" % name)

    def test_switch_exact_zero_is_off(self):
        body = function(HEADER, "agx_win32_lease_reclaim_enabled(void)")
        self.assertIn('getenv("APPLE_AGX_D3D12_LEASE_RECLAIM")', body)
        self.assertIn("mode = v && v[0] == '0' && !v[1] ? 2 : 1;", body)


class LeaseReclaimWiringTests(unittest.TestCase):
    def test_c7cac03a6_made_one_acquire_per_submit(self):
        old = subprocess.run(["git", "-C", str(ROOT), "show",
                              "c7cac03a6:drivers/apple-agx/mesa/winsys/agx_win32_gpuva_batch.c"],
                             capture_output=True, text=True)
        if old.returncode:
            self.skipTest("c7cac03a6 not in this repository")
        self.assertIn("if(!prepare_process_buffers(b,g,&native_render,ranges))", old.stdout)
        self.assertNotIn("lease_reclaim_prepare", old.stdout)

    def test_submit_acquires_through_the_reclaim(self):
        self.assertIn('#include "agx_win32_lease_reclaim.h"', BATCH)
        self.assertEqual(BATCH.count("prepare_process_buffers(b,g,&native_render,ranges)"), 0)
        self.assertEqual(BATCH.count("lease_reclaim_prepare(batch,b,g,&native_render,ranges)"), 1)
        acquire = function(BATCH, "static int lease_acquire(void *c)")
        self.assertIn("return prepare_process_buffers(", acquire)
        retire = function(BATCH, "static int lease_retire(void *c,uint64_t fence,unsigned timeout)")
        self.assertRegex(retire, r"old \? AgxWin32AsahiBatchPoll\(old,timeout\) :\s*AgxWin32GpuvaRetire\(")
        prep = function(BATCH, "static int lease_reclaim_prepare(")
        self.assertIn("agx_win32_lease_acquire(&ops,agx_win32_lease_reclaim_enabled(),words)", prep)
        self.assertIn("AgxWin32AsahiLeaseReclaimWords(words,NULL)", prep)
        self.assertIn("lease_older_count,lease_older_fence,\n      lease_complete,lease_retire,lease_acquire", prep)
        # prepare_process_buffers itself is the c7cac03a6 function (one escape)
        prepare = function(BATCH, "static int prepare_process_buffers(")
        self.assertIn("if(!b->Gpuva.Ops.PrivateEscape(b->Gpuva.Context,&request)) return 0;", prepare)

    def test_msvc_owner_does_not_include_the_getenv_header(self):
        # 3075 build 2026-12-16: MSVC /sdl /WX rejected the header's getenv (C4996) in the D3D12 owner
        self.assertNotIn('#include "agx_win32_lease_reclaim.h"', OWNER)
        self.assertIn('extern "C" int AgxWin32AsahiLeaseReclaimWords(const unsigned add[4], unsigned out[4]);', OWNER)
        self.assertIn("return agx_win32_lease_reclaim_enabled();",
                      function(BATCH, "int AgxWin32AsahiLeaseReclaimWords("))

    def test_receipt_per_present(self):
        self.assertIn('AdmissionUmdDiagnostic("measure-d3d12-lease-reclaim", S_OK, values, 5u);', OWNER)
        present = function(OWNER, 'extern "C" HRESULT AgxD3d12OwnerPreparePresent(')
        self.assertLess(present.index("owner_one_launch_receipt(owner, false);"),
                        present.index("owner_lease_reclaim_receipt();"))


if __name__ == "__main__":
    unittest.main()
