"""GATHER-SHAPE (GPU-COLD-3 §6, measurement): Wom1PoolForceChunks=1 makes new
pool slabs physically chunked (32 x 64 KiB) instead of one contiguous 2 MiB
run, and changes nothing else.

The GPU memory-service deficit splits into a 1-4 MB bytes regime and a 64 MB
pages regime (EXP2390: dense random gather 1.19-1.43x macOS, one-new-page-per-
load 0.91x at 1 MB but 2.30x at 64 MB, N32). Our big buffers sit in contiguous
2 MiB slabs (pool_windows.c AdmissionPoolAllocSlab attempt 0); the experiment
changes only that physical shape: same slab structure, same 64 KiB slot
checks, same granule mapping, residency and unmap.
"""
from pathlib import Path
import hashlib
import os
import subprocess
import tempfile
import unittest

from test_apple_agx_pool_headroom import function
import test_g4_pool_residency_limit as residency_limit

ROOT = Path(__file__).resolve().parents[1]
POOL = ROOT / 'drivers/apple-agx/render-admission/src/pool_windows.c'

HARNESS = r'''
#include <assert.h>
typedef unsigned int ULONG;
typedef int BOOLEAN;
#define TRUE 1
#define FALSE 0
@@FIRST@@
int main(void) {
  assert(AdmissionPoolSlabFirstAttempt(FALSE) == 0u); /* default: the 2 MiB attempt first */
  assert(AdmissionPoolSlabFirstAttempt(TRUE) == 1u);  /* switch: straight to the 64 KiB chunks */
  return 0;
}
'''

# The functions that own residency, mapping and unmap of pool backing: GATHER-SHAPE must
# leave them byte-identical to GP1c 126a2eb0f (sha256 of the extracted function text).
UNCHANGED = {
    'AdmissionPoolFreeSlab': None, 'AdmissionPoolCommitRun': None, 'AdmissionPoolReleaseGranule': None,
    'AdmissionPoolReclaimLocked': None, 'AdmissionPoolSlabAttemptFlags': None,
}


def build_and_run(source):
    with tempfile.TemporaryDirectory() as tmp:
        src, exe = Path(tmp) / 't.c', Path(tmp) / 't'
        src.write_text(source)
        subprocess.run([os.environ.get('CC', 'clang'), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', str(src), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True, timeout=10)


class ForceChunks(unittest.TestCase):
    def test_first_attempt(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Default absent must keep the contiguous 2 MiB attempt first (today's
        slabs bit for bit); the switch must skip only that attempt.
        """
        build_and_run(HARNESS.replace('@@FIRST@@', function(POOL.read_text(), 'AdmissionPoolSlabFirstAttempt')))

    def test_only_the_slab_attempt_loop_changes(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The switch acts only through the attempt loop's start; both
        attempts keep the 64 KiB-slot contiguity/alignment check and the
        2 MiB byte count, so a chunked slab is a valid slab of the same
        layout; both slab callers pass the pool's switch; the switch is read
        at pool start next to ConstructLargePages.
        """
        source = POOL.read_text()
        alloc = function(source, 'AdmissionPoolAllocSlab')
        self.assertIn('for (attempt = AdmissionPoolSlabFirstAttempt(ForceChunks); attempt < 2u; ++attempt) {', alloc)
        self.assertEqual(alloc.count('ForceChunks'), 2, 'ForceChunks: parameter + loop start only')
        self.assertIn('if (MmGetMdlByteCount(mdl) != ADMISSION_POOL_SLAB_BYTES) goto Next;', alloc)
        self.assertIn('if (frames[i * pages + j] != frames[i * pages] + j) goto Next;', alloc)
        self.assertIn('AdmissionPoolAllocSlab(&cost, pool->ConstructLargePages,\n'
                      '                                                      pool->ForceChunks);',
                      function(source, 'AdmissionPoolNewSlab'))
        self.assertIn('AdmissionPoolAllocSlab(&cost, pool->ConstructLargePages, pool->ForceChunks);',
                      function(source, 'AdmissionPoolPrefillWork'))
        self.assertEqual(source.count('AdmissionPoolAllocSlab(&cost'), 2)
        start = function(source, 'AdmissionPoolDemandStart')
        self.assertIn('pool->ForceChunks = AdmissionPoolForceChunksEnabled(Context);', start)

    def test_residency_mapping_and_unmap_unchanged(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Residency, granule mapping, release, reclaim and the slab flags must
        not depend on the switch: their function text is byte-identical to
        GP1c 126a2eb0f, and none of them reads ForceChunks.
        """
        source = POOL.read_text()
        base = subprocess.run(['git', '-C', str(ROOT), 'show',
                               '126a2eb0fd753cc0bde777d739ecbed9887787a2:drivers/apple-agx/render-admission/src/pool_windows.c'],
                              capture_output=True, text=True)
        if base.returncode != 0:
            self.skipTest('GP1c base commit not available')
        for name in UNCHANGED:
            with self.subTest(name=name):
                now = function(source, name)
                self.assertNotIn('ForceChunks', now)
                self.assertEqual(hashlib.sha256(now.encode()).hexdigest(),
                                 hashlib.sha256(function(base.stdout, name).encode()).hexdigest())

    def test_switch_reader(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Only REG_DWORD Wom1PoolForceChunks=1 forces chunked slabs; absent,
        mistyped or other values keep the 2 MiB attempt, and every opened key
        is closed.
        """
        residency_limit.PoolResidencyLimit.check_registry_reader(
            self, 'AdmissionPoolForceChunksEnabled', 'Wom1PoolForceChunks', 1)


if __name__ == '__main__':
    unittest.main()
