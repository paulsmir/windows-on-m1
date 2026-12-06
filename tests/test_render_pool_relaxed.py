"""Relaxed-contiguity slab construction (device value Wom1PoolRelaxed; REG_DWORD 0 = today's chunked path) -- host contract.

WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
P1 (EXP3114 launch 1, arm E1): a 2 MiB request without MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS gives complete 64 KiB-aligned 16-frame
groups for 97.3 % of its frames as a SET (sorted), at 0.030 ms per MiB; in raw MDL order none sat ascending at a slot position
(GranulesOk 0 of 256). The relaxed slab must still hand the layers above it 32 physically contiguous, 64 KiB-aligned granules
(ADMISSION_POOL_SLAB.Pa). A TVB lease is cleared through the slab's MDL; a block's 16 pages may lie anywhere in it, so the clear
must find them (never assume slot * 16) and clear exactly them, through documented partial MDLs (IoBuildPartialMdl), never a
hand-built MDL. This test checks:
  G  the grouper (render_pool_relaxed.c): aligned complete blocks only; ascending and disjoint; waste exact; a short MDL is a
     fallback that writes nothing; duplicates refused; any input order gives the blocks of the sorted input; the 1/8-slack request;
     BlockPositions finds a block's 16 MDL positions in any order and refuses a missing or doubled frame; receipt size 80; a planted
     false check fails under -DNDEBUG (CHECK is always on);
  W  the KMD wiring (pool_windows.c): the switch is read once at pool start as Wom1PoolRelaxed (default 0); the relaxed attempt sits
     between the 2 MiB contiguous attempt and the chunked one, allocates without the contiguity flag from a COPY of the PFN array,
     writes Pa only from the grouper's blocks, frees the whole MDL on any non-Ok status; the lease clear uses BlockPositions and one
     IoBuildPartialMdl per run of adjacent pages, checks every partial MDL's frames, and never uses MmInitializeMdl or writes a PFN
     array; the free path returns the waste; receipt Wom1PoolRelaxedReceipt; cache and release delay unchanged.
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RA = ROOT / "drivers/apple-agx/render-admission"
INCLUDE = RA / "include"
SOURCE = RA / "src/render_pool_relaxed.c"
POOL = RA / "src/pool_windows.c"

PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "render_pool_relaxed.h"

#define CHECK(c) do { if (!(c)) { printf("CHECK_FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
#define G ADMISSION_POOL_RELAXED_GROUP_FRAMES

static unsigned long long frames[4096], copy[4096], runs[64], runs2[64];
static unsigned int pos[16];

static unsigned long long fill(unsigned long long *f, unsigned long long base, unsigned int n, unsigned int gap) {
  unsigned long long k = 0; unsigned int i, j;
  for (i = 0; i < n; ++i) for (j = 0; j < G; ++j) f[k++] = base + (unsigned long long)i * G * (1 + gap) + j;
  return k;
}

static unsigned long long lcg = 12345;
static unsigned long long rnd(void) { lcg = lcg * 6364136223846793005ULL + 1442695040888963407ULL; return lcg >> 33; }
static void shuffle(unsigned long long *f, unsigned long long n) {
  unsigned long long i; for (i = n - 1; i > 0; --i) { unsigned long long j = rnd() % (i + 1), t = f[i]; f[i] = f[j]; f[j] = t; }
}

static int runs_ok(const unsigned long long *r, unsigned int need, const unsigned long long *f, unsigned long long n) {
  unsigned int i; unsigned long long a, b;
  for (i = 0; i < need; ++i) {
    if (r[i] % G) return 0;
    if (i && r[i] < r[i - 1] + G) return 0;
    for (a = r[i]; a < r[i] + G; ++a) {
      int seen = 0;
      for (b = 0; b < n; ++b) if (f[b] == a) { seen = 1; break; }
      if (!seen) return 0;
    }
  }
  return 1;
}

int main(void) {
  unsigned long long n, waste, i;
  ADMISSION_POOL_RELAXED_STATUS st;
  CHECK(ADMISSION_POOL_RELAXED_REQUEST_FRAMES == 576u);
  CHECK(sizeof(ADMISSION_POOL_RELAXED_RECEIPT) == 80u);

  n = fill(frames, 0x40000, 32, 0); memcpy(copy, frames, sizeof(frames[0]) * n);
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedOk && waste == 0 && runs_ok(runs, 32, copy, n) && runs[0] == 0x40000);

  n = fill(frames, 0x100000, 36, 3);
  for (i = 0; i < 64; ++i) frames[n++] = 0x900000 + 1 + 2 * i;
  shuffle(frames, n);
  memcpy(copy, frames, sizeof(frames[0]) * n);
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedOk && waste == n - 32 * G && runs_ok(runs, 32, copy, n));
  AdmissionPoolRelaxedSort(copy, n);
  for (i = 1; i < n; ++i) CHECK(copy[i - 1] < copy[i]);
  st = AdmissionPoolRelaxedGroup(copy, n, 32, runs2, &waste);
  CHECK(st == AdmissionPoolRelaxedOk && memcmp(runs, runs2, sizeof(runs[0]) * 32) == 0);

  n = fill(frames, 0x200001, 40, 1);   /* misaligned by one, spaced: no aligned block inside */
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedShort && waste == n);
  n = fill(frames, 0x300000, 32, 1); frames[5 * G + 7] = 0x7fffff0;
  memset(runs, 0xab, sizeof(runs));
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedShort && waste == n);
  for (i = 0; i < 64; ++i) CHECK(runs[i] == 0xababababababababULL);

  n = fill(frames, 0x400000, 31, 2);
  while (n < ADMISSION_POOL_RELAXED_REQUEST_FRAMES) frames[n] = 0xA00001 + 2 * n, ++n;
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedShort);

  n = fill(frames, 0x500000, 33, 0); frames[n++] = frames[3];
  st = AdmissionPoolRelaxedGroup(frames, n, 32, runs, &waste);
  CHECK(st == AdmissionPoolRelaxedDuplicate && waste == n);

  CHECK(AdmissionPoolRelaxedGroup(0, 512, 32, runs, &waste) == AdmissionPoolRelaxedInvalid);
  CHECK(AdmissionPoolRelaxedGroup(frames, 511, 32, runs, &waste) == AdmissionPoolRelaxedInvalid);
  CHECK(AdmissionPoolRelaxedGroup(frames, 512, 0, runs, &waste) == AdmissionPoolRelaxedInvalid);
  CHECK(AdmissionPoolRelaxedGroup(frames, 512, 32, 0, &waste) == AdmissionPoolRelaxedInvalid);

  /* BlockPositions on the RAW (unsorted) list: a block scattered over the MDL is found page by page, positions ascending */
  {
    unsigned int k;
    n = fill(frames, 0x600000, 36, 1);
    for (i = 0; i < 40; ++i) frames[n++] = 0xB00001 + 2 * i;
    shuffle(frames, n);
    memcpy(copy, frames, sizeof(frames[0]) * n);
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x600000 + 7 * 2 * G, pos) == 1);
    for (k = 0; k < G; ++k) {
      CHECK(frames[pos[k]] >= 0x600000 + 7 * 2 * G && frames[pos[k]] < 0x600000 + 7 * 2 * G + G);
      if (k) CHECK(pos[k] > pos[k - 1]);
    }
    CHECK(memcmp(copy, frames, sizeof(frames[0]) * n) == 0);          /* the PFN array is read only */
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x600000 + 1, pos) == 0);   /* misaligned first frame */
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x600000 + 2 * G * 100, pos) == 0);   /* absent block */
    for (i = 0; i < n; ++i) if (frames[i] == 0x600000 + 3) { frames[i] = 0x7ffff01; break; }   /* one frame missing */
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x600000, pos) == 0);
    frames[n++] = 0x600000 + 2 * G + 5;                                /* one frame twice */
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x600000 + 2 * G, pos) == 0);
    n = fill(frames, 0x700000, 32, 0);                                  /* the contiguous shape: positions slot * 16 .. + 15 */
    CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, 0x700000 + 9 * G, pos) == 1);
    for (k = 0; k < G; ++k) CHECK(pos[k] == 9 * G + k);
  }

  /* the P1 shape, 200 trials: 35 aligned blocks at random bases, strays, the whole list shuffled */
  {
    int t;
    for (t = 0; t < 200; ++t) {
      unsigned int k; n = 0;
      for (k = 0; k < 35; ++k) {
        unsigned long long base = (0x10000ULL + (unsigned long long)k * 97ULL + rnd() % 61ULL) * G;
        unsigned int j; for (j = 0; j < G; ++j) frames[n++] = base + j;
      }
      while (n < 576) frames[n] = 0x9000000ULL + 2 * n + 1, ++n;
      shuffle(frames, n);
      memcpy(copy, frames, sizeof(frames[0]) * n);
      st = AdmissionPoolRelaxedGroup(copy, n, 32, runs, &waste);
      CHECK(st == AdmissionPoolRelaxedOk && waste == 576 - 512 && runs_ok(runs, 32, frames, n));
      for (k = 0; k < 32; ++k) CHECK(AdmissionPoolRelaxedBlockPositions(frames, n, runs[k], pos) == 1);
    }
  }
  printf("GROUPER_OK\n");
  return 0;
}
'''


def build_and_run(prog, extra=()):
    with tempfile.TemporaryDirectory() as d:
        c = os.path.join(d, "m.c")
        exe = os.path.join(d, "m")
        Path(c).write_text(prog)
        r = subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror", *extra, "-I", str(INCLUDE), c,
                            str(SOURCE), "-o", exe], capture_output=True, text=True)
        if r.returncode != 0:
            return None, r.stdout + r.stderr
        r = subprocess.run([exe], capture_output=True, text=True)
        return r.returncode, r.stdout + r.stderr


def body(text, signature):
    i = text.index(signature)
    j = text.index("{", i)
    depth, k = 0, j
    while True:
        depth += {"{": 1, "}": -1}.get(text[k], 0)
        if depth == 0:
            return text[j:k + 1]
        k += 1


class RelaxedGrouper(unittest.TestCase):
    def test_grouper_contract(self):
        rc, out = build_and_run(PROGRAM)
        self.assertEqual(rc, 0, out)
        self.assertIn("GROUPER_OK", out)

    def test_planted_false_check_fails(self):
        prog = PROGRAM.replace("CHECK(ADMISSION_POOL_RELAXED_REQUEST_FRAMES == 576u);",
                               "CHECK(ADMISSION_POOL_RELAXED_REQUEST_FRAMES == 577u);")
        self.assertNotEqual(prog, PROGRAM)
        rc, out = build_and_run(prog, ("-DNDEBUG",))
        self.assertIsNotNone(rc, out)
        self.assertNotEqual(rc, 0, out)
        self.assertIn("CHECK_FAIL", out)


class RelaxedWiring(unittest.TestCase):
    def setUp(self):
        self.pool = POOL.read_text(errors="replace")

    def test_switch_read_once_at_start(self):
        self.assertEqual(len(re.findall(r'L"Wom1PoolRelaxed"', self.pool)), 1)
        self.assertRegex(self.pool, r'pool->Relaxed\s*=\s*AdmissionPoolRelaxedSwitch\(')
        self.assertIn("#define ADMISSION_POOL_RELAXED_DEFAULT 0u", self.pool)

    def test_attempt_order_and_flags(self):
        alloc = body(self.pool, "static ADMISSION_POOL_SLAB *AdmissionPoolAllocSlab(")
        self.assertIn("ADMISSION_POOL_RELAXED_ATTEMPT", alloc)
        order = body(self.pool, "static ULONG AdmissionPoolSlabAttemptOrder(")
        self.assertIn("{0u, ADMISSION_POOL_RELAXED_ATTEMPT, 1u}", order)
        relaxed = body(self.pool, "static BOOLEAN AdmissionPoolRelaxedSlab(")
        self.assertIn("MM_ALLOCATE_FULLY_REQUIRED", relaxed)
        self.assertNotIn("MM_ALLOCATE_REQUIRE_CONTIGUOUS_CHUNKS", relaxed)
        self.assertNotIn("MM_DONT_ZERO_ALLOCATION", relaxed)
        self.assertIn("AdmissionPoolRelaxedGroup(scratch", relaxed)          # a COPY of the PFN array is sorted
        self.assertIn("MmFreePagesFromMdl(mdl)", relaxed)
        self.assertRegex(relaxed, r"slab->Pa\[i\]\s*=\s*\(ULONGLONG\)runs\[i\]\s*<<\s*PAGE_SHIFT")

    def test_lease_clear_finds_pages_with_documented_partial_mdls(self):
        zero = body(self.pool, "static BOOLEAN AdmissionPoolZeroLease(")
        self.assertIn("AdmissionPoolRelaxedBlockPositions(", zero)
        self.assertIn("AdmissionPoolZeroPages(", zero)
        pages = body(self.pool, "static BOOLEAN AdmissionPoolZeroPages(")
        self.assertIn("IoBuildPartialMdl(", pages)
        self.assertIn("MmMapLockedPagesSpecifyCache(", pages)
        self.assertRegex(pages, r"Frames\[i\]|pf\[i\]")                       # every partial MDL's frames checked
        for banned in ("MmInitializeMdl", "MDL_PAGES_LOCKED", "MmGetMdlPfnArray(part)[0] <<"):
            self.assertNotIn(banned, self.pool)

    def test_free_returns_waste(self):
        self.assertIn("AdmissionPoolRelaxedWasteOf(", self.pool)

    def test_receipt_and_defaults(self):
        self.assertIn('Wom1PoolRelaxedReceipt', self.pool)
        self.assertIn("#define ADMISSION_POOL_CACHE_SLABS 64ULL", self.pool)
        self.assertIn("#define ADMISSION_POOL_RELEASE_DELAY_MS 2000ULL", self.pool)


if __name__ == "__main__":
    unittest.main()
