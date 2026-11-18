"""Execute the Windows pool admission/reclaim policy with host event inputs."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'


def function(source, name):
    match = re.search(r'^(?:static | _Use_decl_annotations_ )?.*\b' + name +
                      r'\([^;]*?\)\s*\{', source, re.M)
    if not match:
        raise AssertionError(f'function missing: {name}')
    start = source.index('{', match.start())
    depth = 1
    end = start + 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[match.start():end]


class PoolHeadroomTest(unittest.TestCase):
    def test_windows_admission_and_pressure_reclaim(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        RC53: neutral memory must admit backed creation; LowMemory must stop
        growth. Loss of HighMemory must still return idle surplus now,
        preserving promised backing and every ownership/execution safety gate.
        After a broker Busy response, the periodic worker must eventually
        release idle backing even when no further paging record executes.
        The fixture executes the actual Windows wrappers and portable pools.
        """
        self.run_policy()

    def test_worker_cpp_with_c_allocator_linkage(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The extracted Windows worker and policy must compile as C++ and link
        to the C allocators; this catches /TP syntax and linkage regressions.
        Host compilation is not a native MSVC/WDK x86 build.
        """
        self.run_policy(cpp=True)

    def test_emergency_reserve_is_configured_at_start_and_can_be_switched_off(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        R1: the pool start installs the reserve's samplers and target before
        the pool is published, takes no slab itself, and REG_DWORD
        Wom1PoolMustCompleteReserve=0 leaves the target 0 (the pre-R1 pool).
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        reader = function(source, 'AdmissionPoolEmergencyEnabled')
        self.assertIn('L"Wom1PoolMustCompleteReserve"', reader)
        self.assertIn('return value != 0u;', reader)
        self.assertIn('ZwClose(key)', reader)
        start = function(source, 'AdmissionPoolDemandStart')
        for line in ('pool->Slabs.MayRefill = AdmissionPoolMayRefill;',
                     'pool->Slabs.MayDraw = AdmissionPoolMayDraw;',
                     'pool->Slabs.EmergencyTarget = AdmissionPoolEmergencyEnabled(Context)',
                     '? ADMISSION_POOL_EMERGENCY_SLABS : 0ULL;'):
            self.assertIn(line, start)
            self.assertLess(start.index(line), start.index('Context->PoolDemand = pool;'))
        self.assertNotIn('AdmissionPoolSlabEmergencyRefill', start)
        self.assertEqual(source.count('AdmissionPoolSlabEmergencyRefill('), 2)
        published = function(source, 'AdmissionMemoryPoolMustCompleteReserve')
        self.assertIn('->Slabs.EmergencyTarget != 0ULL', published)

    def test_refuse_drill_is_off_unless_the_device_key_says_so(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        R1 drill: Wom1PoolRefuseDrill defaults to 0 (absent, unreadable or not
        a REG_DWORD), is decoded once before the pool is published, and a
        drilled refusal never enters the pressure wait.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        reader = function(source, 'AdmissionPoolRefuseDrillValue')
        self.assertIn('L"Wom1PoolRefuseDrill"', reader)
        self.assertIn('ULONG value = 0u;', reader)
        self.assertIn('return 0u;', reader)
        self.assertIn('value = 0u;\n  ZwClose(key);', reader)
        start = function(source, 'AdmissionPoolDemandStart')
        line = 'AdmissionPoolDrillDecode(&pool->Drill, AdmissionPoolRefuseDrillValue(Context));'
        self.assertIn(line, start)
        self.assertLess(start.index(line), start.index('Context->PoolDemand = pool;'))
        self.assertEqual(source.count('AdmissionPoolDrillDecode('), 1)
        reserve = function(source, 'AdmissionMemoryPoolReserveEx')
        self.assertIn('if (reserved || drilled || !AdmissionPoolPressureWaits(reason)) return reserved;',
                      reserve)
        self.assertLess(reserve.index('drilled ||'), reserve.index('AdmissionPoolPressureNextWait('))

    def test_pressure_wait_kill_switch_reaches_the_pool(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        rc104: REG_DWORD Wom1PoolPressureWaitMs=0 must restore the pre-rc104
        refusal; the value must pass through the same clamp the fixture runs
        and be latched at pool start, before any creation can wait.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        reader = function(source, 'AdmissionPoolPressureBudgetMs')
        self.assertIn('L"Wom1PoolPressureWaitMs"', reader)
        self.assertIn('value->Type == REG_DWORD', reader)
        self.assertIn('AdmissionPoolPressureBudget(', reader)
        self.assertIn('ADMISSION_POOL_PRESSURE_DEFAULT_BUDGET_MS', reader)
        self.assertIn('ZwClose(key)', reader)
        start = function(source, 'AdmissionPoolDemandStart')
        self.assertIn('pool->Pressure.BudgetMs = AdmissionPoolPressureBudgetMs(Context);',
                      start)
        self.assertLess(start.index('AdmissionPoolPressureBudgetMs'),
                        start.index('Context->PoolDemand = pool;'))

    def run_policy(self, cpp=False):
        source = (RENDER / 'src/pool_windows.c').read_text()
        # R1: the floor verdict shared by growth and the emergency reserve.
        names = ['AdmissionPoolEventState', 'AdmissionPoolFloorReason',
                 'AdmissionPoolMayGrow', 'AdmissionPoolMayRefill',
                 'AdmissionPoolMayDraw', 'AdmissionPoolShouldReclaim']
        if 'static VOID AdmissionPoolReclaimLocked(' in source:
            names.append('AdmissionPoolReclaimLocked')
        # rc104: the floor wait wraps one reservation attempt.
        if 'static BOOLEAN AdmissionPoolReserveOnce(' in source:
            names += ['AdmissionPoolReserveOnce', 'AdmissionPoolPressureEventSet']
        # rc109: the waiting refusal reasons.
        if 'static BOOLEAN AdmissionPoolPressureWaits(' in source:
            names.append('AdmissionPoolPressureWaits')
        names += ['AdmissionMemoryPoolExecuted', 'AdmissionMemoryPoolReserve',
                  'AdmissionMemoryPoolReserveEx', 'AdmissionMemoryPoolUnreserve',
                  'AdmissionMemoryPoolReclaim', 'AdmissionPoolReclaimWork',
                  'AdmissionPoolZeroLeaseTimed', 'AdmissionMemoryPoolTvbTake',
                  'AdmissionMemoryPoolTvbGive']
        with tempfile.TemporaryDirectory(prefix='pool-headroom-') as tmp:
            tmp = Path(tmp)
            defines = re.findall(r'^#define ADMISSION_POOL_(?:SPARE_SLABS|CACHE_SLABS|'
                                 r'RELEASE_DELAY_MS|PREFILL_MIN_BYTES|'
                                 r'EMERGENCY_REFILL_STEP|ATTEMPT_FIRST) .*$', source, re.M)
            (tmp / 'pool_policy.inc').write_text('\n'.join(defines) + '\n\n' +
                '\n\n'.join(function(source, n) for n in names))
            exe = tmp / 'headroom'
            flags = ['-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                     '-I', str(tmp), '-I', str(RENDER / 'include')]
            objects = []
            for name in ('render_pool_demand', 'render_pool_slab'):
                obj = tmp / (name + '.o')
                subprocess.run([os.environ.get('CC', 'clang'), '-std=c11',
                                *flags, '-c', str(RENDER / 'src' / (name + '.c')),
                                '-o', str(obj)], check=True)
                objects.append(str(obj))
            source = RENDER / 'tests/pool_headroom_test.c'
            if cpp:
                cpp_source = tmp / 'policy.cpp'
                cpp_source.write_text(source.read_text())
                source = cpp_source
            subprocess.run([
                os.environ.get('CXX', 'clang++') if cpp else os.environ.get('CC', 'clang'),
                '-std=c++17' if cpp else '-std=c11', *flags,
                *(['-Wno-missing-field-initializers'] if cpp else []),
                str(source), *objects, '-o', str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
