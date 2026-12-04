"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?
Start-stall pool switches of the kernel driver (gap review 2026-12-04, sections 48-49). All are registry values that
change nothing when absent. This test reads the pool source and fails if:
- P3 retention: the cache size or the hold time stop defaulting to today's constants (64 slabs, 2000 ms), the values
  are used without their clamps, or the idle drop / the spare limit go back to the compile-time constants (then the
  registry values would silently do nothing);
- the low-memory rules are touched by the retention change (the early reclaim must still drop the whole cache).
"""
from pathlib import Path
import re
import unittest

ROOT = Path(__file__).resolve().parents[1]
POOL = ROOT / 'drivers/apple-agx/render-admission/src/pool_windows.c'


def body(source, name):
    start = source.index(name)
    return source[start:source.index('\n}\n', start)]


class StallPoolSwitches(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.source = POOL.read_text()

    def test_retention_defaults_are_the_constants(self):
        s = self.source
        self.assertIn('#define ADMISSION_POOL_CACHE_SLABS 64ULL', s)
        self.assertIn('#define ADMISSION_POOL_RELEASE_DELAY_MS 2000ULL', s)
        read = body(s, 'static VOID AdmissionPoolRetentionRead(')
        self.assertIn('*CacheSlabs = ADMISSION_POOL_CACHE_SLABS;', read)
        self.assertIn('*CacheHoldMs = ADMISSION_POOL_RELEASE_DELAY_MS;', read)
        # defaults are assigned before the key is opened, so a missing key keeps them
        self.assertLess(read.index('*CacheHoldMs = ADMISSION_POOL_RELEASE_DELAY_MS;'), read.index('IoOpenDeviceRegistryKey'))
        for name in ('L"Wom1PoolCacheSlabs"', 'L"Wom1PoolCacheHoldMs"'):
            self.assertEqual(s.count(name), 1, name)

    def test_retention_values_are_clamped(self):
        read = body(self.source, 'static VOID AdmissionPoolRetentionRead(')
        self.assertIn('if (*CacheSlabs < ADMISSION_POOL_SPARE_SLABS)', read)
        self.assertIn('if (*CacheSlabs > ADMISSION_POOL_CACHE_SLABS_MAX)', read)
        self.assertIn('if (*CacheHoldMs > ADMISSION_POOL_CACHE_HOLD_MS_MAX)', read)
        self.assertIn('#define ADMISSION_POOL_CACHE_SLABS_MAX 4096ULL', self.source)
        self.assertIn('#define ADMISSION_POOL_CACHE_HOLD_MS_MAX 600000ULL', self.source)

    def test_retention_values_are_the_ones_used(self):
        s = self.source
        self.assertIn('pool->Slabs.SpareLimit = pool->CacheSlabs;', s)
        self.assertNotIn('pool->Slabs.SpareLimit = ADMISSION_POOL_CACHE_SLABS;', s)
        self.assertIn('if (AdmissionPoolNowMs() - pool->LastReserveMs >= pool->CacheHoldMs &&', s)
        self.assertIn('AdmissionPoolRetentionRead(Context, &pool->CacheSlabs, &pool->CacheHoldMs);', s)
        # read before the spare limit is set
        self.assertLess(s.index('AdmissionPoolRetentionRead(Context, &pool->CacheSlabs'),
                        s.index('pool->Slabs.SpareLimit = pool->CacheSlabs;'))

    def test_boot_reserve_is_off_by_default_and_fast_only(self):
        """P2: fails if the reserve can run without its registry value, can reach the chunked slab attempt or the
        large-page construction, calls Windows under the pool lock, ignores LowMemoryCondition or the stop flag, or
        leaves the cache ageing from boot (it would be dropped on the next worker tick)."""
        s = self.source
        read = body(s, 'static VOID AdmissionPoolReserveRead(')
        self.assertIn('*ReserveSlabs = 0ULL;', read)
        self.assertLess(read.index('*ReserveSlabs = 0ULL;'), read.index('IoOpenDeviceRegistryKey'))
        self.assertIn('if (*ReserveSlabs > ADMISSION_POOL_RESERVE_SLABS_MAX)', read)
        self.assertIn('if (seconds > ADMISSION_POOL_RESERVE_DELAY_MAX_S)', read)
        fn = body(s, 'static VOID AdmissionPoolBootReserve(')
        self.assertIn('if (Pool->ReserveSlabs == 0ULL) return;', fn)
        self.assertLess(fn.index('if (Pool->ReserveSlabs == 0ULL) return;'), fn.index('ExAcquireFastMutex'))
        self.assertEqual(fn.count('AdmissionPoolAllocSlabAttempts(&cost, FALSE, 1u);'), 1)
        self.assertNotIn('AdmissionPoolAllocSlab(&cost', fn)
        # the Windows call sits between a release and the next acquire of the pool lock
        call = fn.index('AdmissionPoolAllocSlabAttempts(&cost, FALSE, 1u);')
        self.assertGreater(fn.rindex('ExReleaseFastMutex(&Pool->Lock);', 0, call),
                           fn.rindex('ExAcquireFastMutex(&Pool->Lock);', 0, call))
        self.assertIn('KeReadStateEvent(Pool->LowMemory) != 0', fn)
        self.assertGreaterEqual(fn.count('InterlockedCompareExchange(&Pool->Stopping, 0, 0)'), 3)
        self.assertIn('AdmissionPoolSlabAdopt(&Pool->Slabs, slab)', fn)
        self.assertIn('AdmissionPoolFreeSlab(Pool, slab);', fn)
        self.assertIn('Pool->LastReserveMs = AdmissionPoolNowMs();', fn)
        self.assertIn('Pool->ReserveDone = TRUE;', fn)
        # one attempt means the ready-large-page flag only
        attempts = body(s, 'static ADMISSION_POOL_SLAB *AdmissionPoolAllocSlabAttempts(')
        self.assertIn('for (attempt = 0u; attempt < Attempts; ++attempt) {', attempts)
        flags = body(s, 'static ULONG AdmissionPoolSlabAttemptFlags(')
        self.assertIn('if (Attempt == 0u && !ConstructLargePages) flags |= MM_ALLOCATE_FAST_LARGE_PAGES;', flags)
        # the production slab still makes both attempts
        self.assertIn('return AdmissionPoolAllocSlabAttempts(Cost, ConstructLargePages, 2u);', s)
        # called from the reclaim work item, inside its WorkPending window
        work = body(s, 'static VOID AdmissionPoolReclaimWork(')
        self.assertLess(work.index('AdmissionPoolBootReserve(pool);'),
                        work.index('InterlockedDecrement(&pool->WorkPending);'))

    def test_pressure_rules_are_untouched(self):
        s = self.source
        # the early reclaim still zeroes the spare limit for its drop and restores it
        self.assertRegex(s, r'ULONGLONG spare = Pool->Slabs\.SpareLimit;\s*\+\+Pool->CacheDrops;|'
                            r'ULONGLONG spare = Pool->Slabs\.SpareLimit;')
        self.assertIn('Pool->Slabs.SpareLimit = 0ULL;', s)
        self.assertIn('Pool->Slabs.SpareLimit = spare;', s)


if __name__ == '__main__':
    unittest.main()
