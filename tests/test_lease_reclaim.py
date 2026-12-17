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

3079 (EXP3175 / EXP3186 launch rule): the reclaim returns only the lease. It never retires or
evicts; Evicts stay at the old retire point and their number equals the no-reclaim run.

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
  uint64_t fence[64]; int done[64]; int leased[64]; unsigned count;   /* older submissions, oldest first */
  unsigned used, acquires, release_calls, releases, blocking_waits, order_bad, evicts, early_evicts;
  int gpu_slow; int refuse_all; int wait_fails; int foreign;
  uint64_t next_fence;
} M;
static unsigned m_count(void *c) { return ((M *)c)->count; }
static uint64_t m_fence(void *c, unsigned i) { return ((M *)c)->fence[i]; }
static int m_complete(void *c, uint64_t f) {
  M *m = c; for (unsigned i = 0; i < m->count; ++i) if (m->fence[i] == f) return m->done[i]; return 0; }
/* The 3079 contract: return the lease only; the entry stays (no retire, no Evict). */
static int m_release(void *c, unsigned i, unsigned timeout) {
  M *m = c;
  ++m->release_calls;
  if (i >= m->count || m->foreign || !m->leased[i]) return AGX_WIN32_LEASE_NONE;
  for (unsigned k = 0; k < i; ++k) if (m->leased[k] && m->done[k]) ++m->order_bad; /* oldest completed first */
  if (!m->done[i]) {
    if (!timeout) return AGX_WIN32_LEASE_FAILED;
    ++m->blocking_waits;
    if (m->wait_fails) return AGX_WIN32_LEASE_FAILED;
    for (unsigned k = 0; k <= i; ++k) m->done[k] = 1;   /* the GPU completes in order */
  }
  m->leased[i] = 0; m->used -= SCENE; ++m->releases;
  return AGX_WIN32_LEASE_RELEASED;
}
static int m_acquire(void *c) {
  M *m = c; ++m->acquires;
  if (m->refuse_all || m->used + SCENE > QUOTA) return 0;
  m->used += SCENE; return 1;
}
/* The old retire point (retire_held, window full): the only Evict; the lease returns if still held. */
static void retire_oldest(M *m) {
  assert(m->count);
  m->done[0] = 1; ++m->evicts;
  if (m->leased[0]) m->used -= SCENE;
  memmove(&m->fence[0], &m->fence[1], (m->count - 1) * sizeof(m->fence[0]));
  memmove(&m->done[0], &m->done[1], (m->count - 1) * sizeof(m->done[0]));
  memmove(&m->leased[0], &m->leased[1], (m->count - 1) * sizeof(m->leased[0]));
  --m->count;
}
/* One submit: acquire (P1 or the c7cac03a6 single call), then the batch joins the older list. */
static int submit(M *m, int enabled, unsigned stats[4]) {
  AGX_WIN32_LEASE_RECLAIM_OPS ops = {m, m_count, m_fence, m_complete, m_release, m_acquire};
  const unsigned evicts = m->evicts;
  if (!agx_win32_lease_acquire(&ops, enabled, stats)) return 0;
  m->early_evicts += m->evicts - evicts;                 /* the reclaim itself must never evict */
  if (m->count == WINDOW - 1u) retire_oldest(m);         /* retire_held */
  m->fence[m->count] = ++m->next_fence; m->done[m->count] = !m->gpu_slow; m->leased[m->count] = 1; ++m->count;
  return 1;
}
static unsigned burst(int enabled, int gpu_slow, unsigned n, unsigned quota_free, unsigned stats[4], M *out) {
  M m; memset(&m, 0, sizeof(m)); m.used = quota_free ? 0 : MANAGER; m.gpu_slow = gpu_slow;
  unsigned ok = 0;
  for (unsigned i = 0; i < n; ++i) {
    if (quota_free) m.used = 0;                          /* a KMD with no quota: never refuses */
    if (!submit(&m, enabled, stats)) break;
    ++ok;
  }
  if (out) *out = m;
  return ok;
}
static void fill(M *m, unsigned n, int done, int leased) {
  for (unsigned i = 0; i < n; ++i) { m->fence[i] = i + 1; m->done[i] = done; m->leased[i] = leased; }
  m->count = n;
}
int main(void) {
  unsigned s[4] = {0};
  M m, ref;
  /* RED (c7cac03a6 = one ACQUIRE): the 12th submit of a 14-batch flush is refused, 11 leased. */
  assert(burst(0, 0, 14, 0, NULL, &m) == 11 && m.count == 11 && m.used == MANAGER + 11u * SCENE);
  printf("TODAY refused_at %u held %u used %u\n", 12u, m.count, m.used);
  /* GREEN: the completed older submissions' leases return first; no refusal at all. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 0, 14, 0, s, &m) == 14 && s[1] == 0 && m.blocking_waits == 0 && m.order_bad == 0);
  /* 40 frames' worth of submits, GPU on time: never a refusal. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 0, 200, 0, s, &m) == 200 && s[1] == 0 && s[0] > 0);
  /* 3079: the reclaim never evicts; Evicts happen only at the old retire point, exactly as
   * many as without the reclaim (a KMD with no quota so both runs submit all 200). */
  assert(m.early_evicts == 0);
  assert(burst(0, 0, 200, 1, NULL, &ref) == 200 && burst(1, 0, 200, 1, NULL, &m) == 200);
  assert(m.evicts == ref.evicts && m.early_evicts == 0 && m.count == ref.count);
  printf("EVICTS reclaim %u old %u\n", m.evicts, ref.evicts);
  /* GPU slow (nothing completes by itself): the refusal waits for the oldest, then succeeds. */
  memset(s, 0, sizeof(s));
  assert(burst(1, 1, 14, 0, s, &m) == 14 && s[1] >= 1 && s[2] >= 1 && s[3] >= 1 && m.order_bad == 0 &&
         m.early_evicts == 0);
  /* Bounded: a KMD that refuses for another reason fails after at most one wait per older submission. */
  memset(&m, 0, sizeof(m)); m.used = MANAGER; m.refuse_all = 1; fill(&m, 5, 0, 1);
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    memset(s, 0, sizeof(s));
    assert(!agx_win32_lease_acquire(&ops, 1, s));
    assert(m.acquires == 1u + 5u && s[1] == 1 && s[2] == 5 && m.count == 5 && m.evicts == 0);
  }
  /* Entries whose lease is already back (or another context's) cost no wait; fail after one ACQUIRE. */
  memset(&m, 0, sizeof(m)); m.used = QUOTA; fill(&m, 4, 1, 0);
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    memset(s, 0, sizeof(s));
    assert(!agx_win32_lease_acquire(&ops, 1, s) && s[2] == 0 && m.acquires == 1u && m.blocking_waits == 0);
  }
  memset(&m, 0, sizeof(m)); m.used = QUOTA; m.foreign = 1; fill(&m, 3, 0, 1);
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    assert(!agx_win32_lease_acquire(&ops, 1, NULL) && m.acquires == 1u && m.blocking_waits == 0);
  }
  /* No older submission: exactly one ACQUIRE, the original failure. */
  memset(&m, 0, sizeof(m)); m.used = QUOTA;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    assert(!agx_win32_lease_acquire(&ops, 1, NULL) && m.acquires == 1 && m.release_calls == 0);
  }
  /* A wait that does not complete stops the loop and returns the failure (no spin). */
  memset(&m, 0, sizeof(m)); m.used = QUOTA; m.wait_fails = 1; fill(&m, 3, 0, 1);
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    assert(!agx_win32_lease_acquire(&ops, 1, NULL) && m.acquires == 1 && m.blocking_waits == 1);
  }
  /* The sweep is non-blocking, passes over returned leases, stops at the first running submission,
   * and leaves every entry in place (no retire). */
  memset(&m, 0, sizeof(m)); m.used = MANAGER + 3u * SCENE;
  m.fence[0] = 1; m.done[0] = 1; m.leased[0] = 0;
  m.fence[1] = 2; m.done[1] = 1; m.leased[1] = 1;
  m.fence[2] = 3; m.done[2] = 0; m.leased[2] = 1;
  m.fence[3] = 4; m.done[3] = 1; m.leased[3] = 1; m.count = 4;
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    assert(agx_win32_lease_sweep(&ops) == 1 && m.blocking_waits == 0 && m.count == 4 &&
           !m.leased[1] && m.leased[2] && m.leased[3] && m.evicts == 0);
  }
  /* Off: exactly one ACQUIRE, no release. */
  memset(&m, 0, sizeof(m)); m.used = MANAGER; fill(&m, 1, 1, 1);
  {
    AGX_WIN32_LEASE_RECLAIM_OPS ops = {&m, m_count, m_fence, m_complete, m_release, m_acquire};
    assert(agx_win32_lease_acquire(&ops, 0, NULL) && m.acquires == 1 && m.release_calls == 0);
  }
  puts("LEASE_RECLAIM_OK");
  return 0;
}
"""

MUTATIONS = {
    "sweep never stops at a running submission (blocking sweep)":
        ("      if (!ops->complete(ops->ctx, ops->fence(ops->ctx, i)))\n         break;\n      r = ops->release(ops->ctx, i, 0);",
         "      r = ops->release(ops->ctx, i, AGX_WIN32_LEASE_RECLAIM_WAIT_MS);"),
    "sweep newest first":
        ("r = ops->release(ops->ctx, i, 0);", "r = ops->release(ops->ctx, n - 1u - i, 0);"),
    "sweep stops at a returned lease":
        ("      if (r == AGX_WIN32_LEASE_RELEASED)\n         ++released;",
         "      if (r != AGX_WIN32_LEASE_RELEASED)\n         break;\n      ++released;"),
    "no sweep before the ACQUIRE":
        ("const unsigned pre = agx_win32_lease_sweep(ops);", "const unsigned pre = 0;"),
    "no retry after the wait":
        ("      if (ops->acquire(ops->ctx))\n         return 1;\n   }",
         "      (void)0;\n   }"),
    "unbounded wait loop":
        ("for (i = 0; i < n && i < ops->count(ops->ctx); ++i) {", "for (i = 0; ; i = i < n ? i + 1 : 0) {"),
    "a failed wait keeps looping":
        ("      if (r == AGX_WIN32_LEASE_FAILED)\n         break;\n      if (r == AGX_WIN32_LEASE_NONE)",
         "      if (r == AGX_WIN32_LEASE_FAILED)\n         continue;\n      if (r == AGX_WIN32_LEASE_NONE)"),
    "a returned lease counts as a wait":
        ("      if (r == AGX_WIN32_LEASE_NONE)\n         continue;", "      (void)0;"),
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
        self.assertRegex(out, r"EVICTS reclaim (\d+) old \1\n")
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
        release = function(BATCH, "static int lease_release(void *c,unsigned index,unsigned timeout)")
        # 3079: only the lease returns; no retire, no Evict, no BatchPoll on this path
        code = re.sub(r"/\*.*?\*/", "", release, flags=re.S)
        for name in ("AgxWin32GpuvaRetire", "AgxWin32AsahiBatchPoll", "Evict", "Retired"):
            self.assertNotIn(name, code, name)
        self.assertIn("return release_lease(b,og) ? AGX_WIN32_LEASE_RELEASED : AGX_WIN32_LEASE_FAILED;", release)
        self.assertIn("if(!AgxWin32GpuvaComplete(&b->Gpuva,fence)) return AGX_WIN32_LEASE_FAILED;", release)
        self.assertNotIn("lease_retire", BATCH)
        prep = function(BATCH, "static int lease_reclaim_prepare(")
        self.assertIn("agx_win32_lease_acquire(&ops,agx_win32_lease_reclaim_enabled(),words)", prep)
        self.assertIn("AgxWin32AsahiLeaseReclaimWords(words,NULL)", prep)
        self.assertIn("lease_older_count,lease_older_fence,\n      lease_complete,lease_release,lease_acquire", prep)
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
