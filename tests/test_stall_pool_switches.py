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

    def test_pressure_rules_are_untouched(self):
        s = self.source
        # the early reclaim still zeroes the spare limit for its drop and restores it
        self.assertRegex(s, r'ULONGLONG spare = Pool->Slabs\.SpareLimit;\s*\+\+Pool->CacheDrops;|'
                            r'ULONGLONG spare = Pool->Slabs\.SpareLimit;')
        self.assertIn('Pool->Slabs.SpareLimit = 0ULL;', s)
        self.assertIn('Pool->Slabs.SpareLimit = spare;', s)


if __name__ == '__main__':
    unittest.main()
