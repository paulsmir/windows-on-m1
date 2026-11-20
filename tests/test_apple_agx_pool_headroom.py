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

    def test_oom_place_takes_room_op_in_pool_windows(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        OOM B1 (a): the driver wires the Room op, so a page-in short of free
        slots releases releasable granules before it asks Windows for a slab
        (behaviour pinned in pool_headroom_test.c). A missing wire silently
        restores the old order.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        self.assertIn('ops.Room = AdmissionPoolCommitRoom;', source)
        self.assertIn('AdmissionPoolSlabRoom(', source)

    @unittest.expectedFailure
    def test_b1_d4_unpromised_page_in_from_reserve(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        EXPECTED FAILURE (B1 model, OOM note D4, architect 2026-11-19): a
        page-in of an allocation the UMD evicted and unpromised must be
        served from the must-complete reserve and counted, failing only when
        the reserve is empty. Today it fails with PlaceNoMemory. The KMD
        change waits for the B1 decision (U1/U8 readings).
        """
        self.run_policy(extra=('-DOOM_B1_STRICT_UNPROMISED',))

    def test_worker_cpp_with_c_allocator_linkage(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        The extracted Windows worker and policy must compile as C++ and link
        to the C allocators; this catches /TP syntax and linkage regressions.
        Host compilation is not a native MSVC/WDK x86 build.
        """
        self.run_policy(cpp=True)

    def test_emergency_reserve_start_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it reads the text of
        pool_windows.c (the registry access is Windows-only). The reserve's
        behaviour runs in pool_headroom_test.c and render_pool_slab_test.c.
        R1 wiring: the pool start installs the reserve's samplers and target before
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

    def test_refuse_drill_default_off_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: it reads the text of
        pool_windows.c. R1 drill: Wom1PoolRefuseDrill defaults to 0 (absent,
        unreadable or not a REG_DWORD), is armed once before the pool is
        published, and a drilled refusal never enters the pressure wait.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        reader = function(source, 'AdmissionPoolRefuseDrillStart')
        self.assertIn('#define ADMISSION_POOL_REFUSE_DRILL_VALUE L"Wom1PoolRefuseDrill"\n', source)
        self.assertIn('ADMISSION_POOL_REFUSE_DRILL_VALUE, &value)', reader)
        self.assertIn('ULONG value = 0u, pid = 0u, skip = 0u;', reader)
        self.assertIn('value = 0u;\n', reader)
        self.assertIn('ZwClose(key);', reader)
        start = function(source, 'AdmissionPoolDemandStart')
        line = 'AdmissionPoolRefuseDrillStart(Context, &pool->Drill);'
        self.assertIn(line, start)
        self.assertLess(start.index(line), start.index('Context->PoolDemand = pool;'))
        self.assertNotIn('AdmissionPoolDrillDecode(', source)
        self.assertEqual(source.count('AdmissionPoolDrillArmOnce(Drill, value,'), 1)
        reserve = function(source, 'AdmissionMemoryPoolReserveEx')
        self.assertIn('if (reserved || drilled || !AdmissionPoolPressureWaits(reason)) return reserved;',
                      reserve)
        self.assertLess(reserve.index('drilled ||'), reserve.index('AdmissionPoolPressureNextWait('))

    def test_refuse_drill_consume_then_arm_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: the registry access is
        Windows-only, so this pins the text of pool_windows.c; the
        consume-then-arm order itself runs on the host in
        render_pool_demand_test.c (test_refuse_drill_is_one_shot).
        D1: a Wom1PoolRefuseDrill left in the device key re-armed at every
        pool start and refused the next boot's first creations (DWM). The
        value is one-shot: the only arming path is AdmissionPoolDrillArmOnce
        with a clear callback that writes REG_DWORD 0 to the same value on the
        same key handle and flushes the key; any failure arms nothing.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        clear = function(source, 'AdmissionPoolRefuseDrillClear')
        # C3: the drill value first, then its filter values, then the flush;
        # any failure returns 0 (nothing armed)
        self.assertIn('ADMISSION_POOL_REFUSE_DRILL_VALUE, ADMISSION_POOL_REFUSE_DRILL_PID_VALUE,\n'
                      '      ADMISSION_POOL_REFUSE_DRILL_SKIP_VALUE', clear)
        self.assertIn('RtlInitUnicodeString(&name, names[i]);', clear)
        self.assertRegex(clear, r'if \(!NT_SUCCESS\(ZwSetValueKey\(\(HANDLE\)Key, &name, 0u, '
                                r'REG_DWORD,\s*&zero, \(ULONG\)sizeof\(zero\)\)\)\)\s*'
                                r'return 0;')
        self.assertIn('return NT_SUCCESS(ZwFlushKey((HANDLE)Key)) ? 1 : 0;', clear)
        self.assertLess(clear.index('ZwSetValueKey('), clear.index('ZwFlushKey('))
        self.assertIn('ULONG zero = 0u;', clear)
        reader = function(source, 'AdmissionPoolRefuseDrillStart')
        self.assertIn('KEY_QUERY_VALUE | KEY_SET_VALUE', reader)
        self.assertIn('AdmissionPoolReadDword(key, ADMISSION_POOL_REFUSE_DRILL_VALUE, &value)',
                      reader)
        self.assertIn('AdmissionPoolDrillArmOnce(Drill, value, pid, skip,\n'
                      '                            AdmissionPoolRefuseDrillClear, (void *)key);',
                      reader)
        # C3: the filter values are read with the drill value, before the arm
        for name in ('ADMISSION_POOL_REFUSE_DRILL_PID_VALUE, &pid)',
                     'ADMISSION_POOL_REFUSE_DRILL_SKIP_VALUE, &skip)'):
            self.assertIn(name, reader)
            self.assertLess(reader.index(name), reader.index('AdmissionPoolDrillArmOnce(Drill, value,'))
        self.assertIn('pid = 0u;', reader)
        self.assertIn('skip = 0u;', reader)
        self.assertIn('#define ADMISSION_POOL_REFUSE_DRILL_PID_VALUE L"Wom1PoolRefuseDrillPid"\n', source)
        self.assertIn('#define ADMISSION_POOL_REFUSE_DRILL_SKIP_VALUE L"Wom1PoolRefuseDrillSkip"\n', source)
        # C3: the process is the one in whose context the creation runs
        once = function(source, 'AdmissionPoolReserveOnce')
        self.assertRegex(once, r'AdmissionPoolDrillTake\(&pool->Drill,\s*'
                               r'\(Flags & ADMISSION_POOL_RESERVE_MUST_COMPLETE\) != 0u,\s*'
                               r'\(unsigned int\)HandleToULong\(PsGetCurrentProcessId\(\)\)\);')
        arm = reader.index('AdmissionPoolDrillArmOnce(Drill, value,')
        self.assertLess(reader.index('AdmissionPoolReadDword('), arm)
        self.assertLess(arm, reader.index('ZwClose(key);'))
        # a key that cannot be opened for writing: nothing is armed
        self.assertRegex(reader, r'KEY_QUERY_VALUE \| KEY_SET_VALUE, &key\)\)\) \{\s*'
                                 r'AdmissionPoolDrillArmOnce\(Drill, 0u, 0u, 0u, NULL, NULL\);\s*return;')
        self.assertEqual(source.count('L"Wom1PoolRefuseDrill"'), 1)
        self.assertIn('receipt.DrillPending = AdmissionPoolDrillReceiptPending(&pool->Drill);',
                      source)

    def test_refuse_drill_run_time_poll_wiring_source_contract(self):
        """WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

        Source-contract (wiring) test, not behavioural: the timer, the DPC and
        the registry are Windows-only; the worker's poll itself runs on the
        host in pool_headroom_test.c (test_refuse_drill_armed_at_run_time).
        C2: a drill could only be armed by an adapter restart. The periodic
        timer now runs for as long as the pool runs (every unlock arms it, so
        the maximum delay between writing the value and the arm is one
        ADMISSION_POOL_RECLAIM_PERIOD_MS plus the work-queue latency); the
        reclaim body runs only on wakes a reclaim condition asked for
        (ReclaimWake), as before; the worker reads the value through the
        unchanged start path, outside the pool lock, only while no drill is
        pending, and adopts it under the lock.
        """
        source = (RENDER / 'src/pool_windows.c').read_text()
        unlock = function(source, 'AdmissionMemoryPoolUnlock')
        wake = function(source, 'AdmissionPoolWakeWanted')
        # C4: the pre-C2 reclaim condition, verbatim from 15491976e, decides
        # the reclaim wake; only the opt-in switch adds a wake without it.
        self.assertRegex(wake, r'if \(Pool->Demand\.Candidates != 0u \|\|\s*'
                               r'AdmissionPoolSlabHasSurplus\(&Pool->Slabs, '
                               r'ADMISSION_POOL_SPARE_SLABS\)\) \{\s*'
                               r'Pool->ReclaimWake = TRUE;\s*return TRUE;\s*\}\s*'
                               r'return Pool->Drill\.PollEnabled != 0u \? TRUE : FALSE;')
        self.assertRegex(unlock, r'if \(AdmissionPoolWakeWanted\(pool\) &&\s*'
                                 r'InterlockedCompareExchange\(&pool->Stopping, 0, 0\) == 0 &&\s*'
                                 r'InterlockedCompareExchange\(&pool->TimerArmed, 1, 0\) == 0\) \{\s*'
                                 r'LARGE_INTEGER due;\s*'
                                 r'due\.QuadPart = -ADMISSION_POOL_RECLAIM_PERIOD_MS \* 10000LL;\s*'
                                 r'\(void\)KeSetTimer\(&pool->Timer, due, &pool->Dpc\);')
        self.assertEqual(unlock.count('KeSetTimer('), 1)
        self.assertLess(unlock.index('KeSetTimer('), unlock.index('ExReleaseFastMutex(&pool->Lock);'))
        self.assertIn('pool->Drill.Arms', unlock[:unlock.index('BOOLEAN exact')])
        work = function(source, 'AdmissionPoolReclaimWork')
        self.assertIn('if (pool->ReclaimWake) {', work)
        self.assertIn('pool->ReclaimWake = FALSE;', work)
        self.assertIn('poll = pool->Drill.PollEnabled != 0u &&\n'
                      '             AdmissionPoolDrillPending(&pool->Drill) == 0u ? TRUE : FALSE;', work)
        self.assertEqual(source.count('AdmissionPoolRefuseDrillPoll(pool)'), 1)
        # C4 + G1: the switch is read once at pool start, before publication,
        # and is ONE-SHOT: a 1 is written back as REG_DWORD 0 and the key
        # flushed (AdmissionPoolDrillPollArmOnce: consume, then enable; the
        # order itself runs on the host in render_pool_demand_test.c); a key
        # that cannot be opened for writing enables nothing (no clear given).
        self.assertIn('#define ADMISSION_POOL_REFUSE_DRILL_POLL_VALUE L"Wom1PoolRefuseDrillPoll"\n',
                      source)
        self.assertEqual(source.count('L"Wom1PoolRefuseDrillPoll"'), 1)
        clear = function(source, 'AdmissionPoolRefuseDrillPollClear')
        self.assertIn('RtlInitUnicodeString(&name, ADMISSION_POOL_REFUSE_DRILL_POLL_VALUE);', clear)
        self.assertRegex(clear, r'return NT_SUCCESS\(ZwSetValueKey\(\(HANDLE\)Key, &name, 0u, '
                                r'REG_DWORD,\s*&zero, \(ULONG\)sizeof\(zero\)\)\) &&\s*'
                                r'NT_SUCCESS\(ZwFlushKey\(\(HANDLE\)Key\)\) \? 1 : 0;')
        reader = function(source, 'AdmissionPoolRefuseDrillPollStart')
        self.assertIn('KEY_QUERY_VALUE | KEY_SET_VALUE, &key', reader)
        self.assertIn('AdmissionPoolReadDword(key, ADMISSION_POOL_REFUSE_DRILL_POLL_VALUE, &value)',
                      reader)
        self.assertIn('AdmissionPoolDrillPollArmOnce(Drill, value,\n'
                      '      writable ? AdmissionPoolRefuseDrillPollClear : NULL, (void *)key);',
                      reader)
        self.assertLess(reader.index('AdmissionPoolReadDword('),
                        reader.index('AdmissionPoolDrillPollArmOnce(Drill, value,'))
        self.assertLess(reader.index('AdmissionPoolDrillPollArmOnce(Drill, value,'),
                        reader.rindex('ZwClose(key);'))
        self.assertNotIn('PollEnabled =', reader)
        self.assertNotIn('AdmissionPoolRefuseDrillPollEnabled', source)
        start = function(source, 'AdmissionPoolDemandStart')
        line = 'AdmissionPoolRefuseDrillPollStart(Context, &pool->Drill);'
        self.assertIn(line, start)
        self.assertLess(start.index(line), start.index('Context->PoolDemand = pool;'))
        self.assertLess(start.index('AdmissionPoolRefuseDrillStart(Context, &pool->Drill);'),
                        start.index(line))
        call = work.index('if (poll) AdmissionPoolRefuseDrillPoll(pool);')
        self.assertLess(work.index('AdmissionMemoryPoolUnlock(pool->Context);'), call)
        self.assertLess(call, work.index('InterlockedDecrement(&pool->WorkPending);'))
        poll = function(source, 'AdmissionPoolRefuseDrillPoll')
        self.assertLess(poll.index('AdmissionPoolRefuseDrillStart(Pool->Context, &fresh);'),
                        poll.index('AdmissionMemoryPoolLock(Pool->Context)'))
        self.assertLess(poll.index('AdmissionMemoryPoolLock(Pool->Context)'),
                        poll.index('AdmissionPoolDrillAdopt(&Pool->Drill, &fresh)'))
        self.assertLess(poll.index('AdmissionPoolDrillAdopt(&Pool->Drill, &fresh)'),
                        poll.index('AdmissionMemoryPoolUnlock(Pool->Context);'))
        comment = source[source.index('/* C2 (run-time arm'):source.index('static VOID AdmissionPoolRefuseDrillPoll(')]
        self.assertIn('ADMISSION_POOL_RECLAIM_PERIOD_MS (500 ms)', comment)
        self.assertIn('#define ADMISSION_POOL_RECLAIM_PERIOD_MS 500LL\n', source)
        # the start path is unchanged and still the only reader
        # forward declaration, definition, pool start, worker poll
        self.assertEqual(source.count('AdmissionPoolRefuseDrillStart('), 4)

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

    def run_policy(self, cpp=False, extra=()):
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
                  'AdmissionMemoryPoolReclaim', 'AdmissionPoolWakeWanted',
                  'AdmissionPoolRefuseDrillPoll',
                  'AdmissionPoolReclaimWork',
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
                '-std=c++17' if cpp else '-std=c11', *flags, *extra,
                *(['-Wno-missing-field-initializers'] if cpp else []),
                str(source), *objects, '-o', str(exe),
            ], check=True)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == '__main__':
    unittest.main()
