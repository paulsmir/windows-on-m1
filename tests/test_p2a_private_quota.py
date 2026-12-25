"""P2a: per-process private scene limit from the working set, pool reserve checked with the grant.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
EXP3194 (STANDING 3079, Portal 2 borderless 2560x1600 MSAA 4x): 53 ACQUIREs
were refused by the constant per-process quota (owner 246 + 1 > 246) while the
pool had 170 units free; P1 recovered each by waiting for the oldest
submission. The real allocator (apple_agx_g3_private_pool.h) and scene sizing
(apple_agx_g3_private_storage.h, apple_agx_g4_submit.h) run here:
- the EXP3194 numbers are refused at 246 (today) and granted once the
  process's limit is raised from its own 4x scene (322 = 66 + 16 x 16);
- the 1x 2560x1600 full-screen scene asks 242 -> the limit stays 246;
- the limit only grows, never below 246, never above the 512-unit private VA;
- units above 246 need APPLE_AGX_G3_PROCESS_RESERVE_UNITS (82) free after the
  grant, evaluated in the allocator's own pass: two processes growing at once
  under the caller's lock never leave the pool below the reserve (threads);
- a process within 246 is unaffected by the reserve (today's behaviour);
- forgetting the owner returns it to 246.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / "drivers/apple-agx/shared/include"

CASE = r"""
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include "apple_agx_g3_private_storage.h"

static APPLE_AGX_G3_PRIVATE_POOL pool;  /* a refusal leaves it byte-identical */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;  /* State->Lock */

static unsigned owned(unsigned long long owner) {
  APPLE_AGX_G3_PRIVATE_POOL_STATS s; AppleAgxG3PrivatePoolStats(&pool, owner, &s); return s.OwnerUnits;
}
static unsigned global_units(void) {
  APPLE_AGX_G3_PRIVATE_POOL_STATS s; AppleAgxG3PrivatePoolStats(&pool, 0, &s); return s.GlobalUnits;
}
static void take(unsigned long long owner, unsigned units) {
  /* 8 MiB (128-unit) extents at most per allocation */
  while (units) {
    unsigned n = units > 128u ? 128u : units; APPLE_AGX_G3_PRIVATE_EXTENT e;
    assert(AppleAgxG3PrivateAllocate(&pool, owner, n * APPLE_AGX_G3_PRIVATE_UNIT, &e));
    units -= n;
  }
}
static int one(unsigned long long owner) {
  APPLE_AGX_G3_PRIVATE_EXTENT e;
  return AppleAgxG3PrivateAllocate(&pool, owner, APPLE_AGX_G3_PRIVATE_UNIT, &e);
}
static unsigned limit_on(unsigned clusters, unsigned w, unsigned h, unsigned uh, unsigned *scene) {
  APPLE_AGX_G4_NATIVE_RENDER r; memset(&r, 0, sizeof(r));
  r.WidthPx = (unsigned short)w; r.HeightPx = (unsigned short)h; r.Layers = 1;
  r.UtileWidthPx = 32; r.UtileHeightPx = (unsigned char)uh; r.Samples = 1;
  return AppleAgxG3PrivateSceneLimitUnits(&r, clusters, scene);
}
static unsigned limit_for(unsigned w, unsigned h, unsigned uh, unsigned *scene) { return limit_on(0, w, h, uh, scene); }

static void *grow(void *arg) {
  unsigned long long owner = (unsigned long long)(size_t)arg;
  for (;;) {
    pthread_mutex_lock(&lock);
    int ok = one(owner);
    unsigned g = global_units();
    if (ok && owned(owner) > APPLE_AGX_G3_PROCESS_UNITS)
      assert(APPLE_AGX_G3_PRIVATE_UNITS - g >= APPLE_AGX_G3_PROCESS_RESERVE_UNITS);
    pthread_mutex_unlock(&lock);
    if (!ok) break;
  }
  return NULL;
}

int main(void) {
  unsigned s1, s4;
  const unsigned l1 = limit_for(2560, 1600, 32, &s1), l4 = limit_for(2560, 1600, 16, &s4);
  assert(s1 == 11 && l1 == 66 + 16 * 11);       /* DWM/GM 1x full screen: 242 */
  assert(s4 == 16 && l4 == 66 + 16 * 16);       /* EXP3194 Portal 4x: 322 */
  assert(limit_on(1, 2560, 1600, 32, &s1) == l1 && s1 == 11);
  assert(limit_on(1, 2560, 1600, 16, &s4) == 66 + 16 * 7 && s4 == 7);  /* sized for M1's one cluster */

  /* EXP3194: Portal (owner 7) at 246, others 608 -> global 854. */
  take(7, 246); take(100, 128); take(101, 128); take(102, 128); take(103, 128); take(104, 96);
  assert(owned(7) == 246 && global_units() == 854);
  assert(AppleAgxG3PrivateDecide(&pool, 7, 1) == APPLE_AGX_G3_POOL_DECISION_LIMIT); { APPLE_AGX_G3_PRIVATE_POOL before = pool; assert(!one(7)); assert(!memcmp(&pool, &before, sizeof(pool))); }   /* today */
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 7, l1) == 246);              /* 1x asks 242 */
  assert(!one(7));
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 7, l4) == 322);
  assert(AppleAgxG3PrivateDecide(&pool, 7, 1) == APPLE_AGX_G3_POOL_DECISION_GREW); assert(one(7));
  take(7, 75); assert(owned(7) == 322 && global_units() == 930);             /* the 16-pass burst */
  assert(AppleAgxG3PrivateDecide(&pool, 7, 1) == APPLE_AGX_G3_POOL_DECISION_LIMIT); { APPLE_AGX_G3_PRIVATE_POOL before = pool; assert(!one(7)); assert(!memcmp(&pool, &before, sizeof(pool))); }   /* L is a bound */

  /* Monotonic, clamped. */
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 7, 300) == 322);
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 7, 9999) == APPLE_AGX_G3_PROCESS_UNITS_MAX);
  assert(AppleAgxG3PrivateOwnerLimit(&pool, 7) == 512);
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 8, 100) == 246);

  /* Reserve: 930 used, 94 free. Portal may grow to leave exactly 82 free. */
  for (unsigned i = 0; i < 12; ++i) assert(one(7));
  assert(global_units() == 942 && APPLE_AGX_G3_PRIVATE_UNITS - global_units() == 82);
  assert(AppleAgxG3PrivateDecide(&pool, 7, 1) == APPLE_AGX_G3_POOL_DECISION_RESERVE); { APPLE_AGX_G3_PRIVATE_POOL before = pool; assert(!one(7)); assert(!memcmp(&pool, &before, sizeof(pool))); }
  /* A process within 246 still takes the reserve as today. */
  assert(AppleAgxG3PrivateDecide(&pool, 105, 1) == APPLE_AGX_G3_POOL_DECISION_BASE); assert(one(105));

  /* Forget: back to 246. */
  AppleAgxG3PrivateForgetOwner(&pool, 7);
  assert(AppleAgxG3PrivateOwnerLimit(&pool, 7) == 246);
  assert(AppleAgxG3PrivateDecide(&pool, 7, 1) == APPLE_AGX_G3_POOL_DECISION_LIMIT); { APPLE_AGX_G3_PRIVATE_POOL before = pool; assert(!one(7)); assert(!memcmp(&pool, &before, sizeof(pool))); }

  /* Two processes growing at once under the lock: never below the reserve. */
  memset(&pool, 0, sizeof(pool));
  take(20, 246); take(21, 246); take(100, 128); take(101, 128); take(102, 128);
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 20, 512) == 512);
  assert(AppleAgxG3PrivateRaiseOwnerLimit(&pool, 21, 512) == 512);
  pthread_t a, b;
  assert(!pthread_create(&a, NULL, grow, (void *)(size_t)20));
  assert(!pthread_create(&b, NULL, grow, (void *)(size_t)21));
  assert(!pthread_join(a, NULL) && !pthread_join(b, NULL));
  assert(APPLE_AGX_G3_PRIVATE_UNITS - global_units() == APPLE_AGX_G3_PROCESS_RESERVE_UNITS);
  assert(owned(20) + owned(21) == 2 * 246 + (1024 - 3 * 128 - 2 * 246 - 82));
  puts("P2A PASS");
  return 0;
}
"""


class P2aPrivateQuota(unittest.TestCase):
    def test_real_pool(self):
        with tempfile.TemporaryDirectory(prefix="p2a-") as path:
            tmp = Path(path)
            (tmp / "case.c").write_text(CASE)
            for lang, std in (("c", "c11"), ("c++", "c++17")):
                with self.subTest(language=lang):
                    exe = tmp / ("case-" + lang.replace("+", "p"))
                    built = subprocess.run(["clang", "-x", lang, "-std=" + std, "-Wall", "-Wextra",
                                            "-Wno-missing-field-initializers", "-pthread",
                                            "-fsanitize=address,undefined", "-g", "-I", str(INC),
                                            str(tmp / "case.c"), "-o", str(exe)],
                                           capture_output=True, text=True)
                    self.assertEqual(built.returncode, 0, built.stderr[-4000:])
                    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-4000:])
                    self.assertIn("P2A PASS", run.stdout)

    def test_red_today_constant_refuses_the_exp3194_grant(self):
        source = (INC / "apple_agx_g3_private_pool.h").read_text()
        self.assertIn("AppleAgxG3PrivateOwnerLimit(p,owner)", source)
        self.assertNotIn("count > APPLE_AGX_G3_PROCESS_UNITS-used", source,
                         "the constant per-process check must be gone from the allocator")


if __name__ == "__main__":
    unittest.main()
