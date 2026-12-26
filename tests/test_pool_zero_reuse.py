"""A pool slot that another process used reads as zero when it is committed again."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

from tests.test_apple_agx_pool_headroom import function

ROOT = Path(__file__).resolve().parents[1]
RENDER = ROOT / 'drivers/apple-agx/render-admission'
WINDOWS = RENDER / 'src/pool_windows.c'
SLAB = RENDER / 'src/render_pool_slab.c'
NAMES = ('AdmissionPoolZeroSlots', 'AdmissionPoolZeroRun', 'AdmissionPoolCommitRun',
         'AdmissionPoolReleaseGranule', 'AdmissionPoolCleanAhead')

# file, name, text, replacement
FAULTS = [
    (WINDOWS, 'commit does not clear', '  AdmissionPoolZeroRun(pool, First, Count);\n', ''),
    (WINDOWS, 'clears the wrong slots', 'if (Pool->RunZero[i] != 0u) continue;',
     'if (Pool->RunZero[i] == 0u) continue;'),
    (WINDOWS, 'a failed clear counts as done', '      if (cleared) {\n        AdmissionPoolSlabNoteZero',
     '      cleared = TRUE;\n      if (cleared) {\n        AdmissionPoolSlabNoteZero'),
    (WINDOWS, 'clears one slot of a run', 'RtlZeroMemory(cpu, (SIZE_T)bytes);',
     'RtlZeroMemory(cpu, (SIZE_T)ADMISSION_POOL_DEMAND_GRANULE);'),
    (WINDOWS, 'takes the lock again without a gap',
     '    KeStallExecutionProcessor(ADMISSION_POOL_CLEAN_GAP_US);\n', ''),
    (WINDOWS, 'waits although stopping',
     '    if (left == 0u || InterlockedCompareExchange(&Pool->Stopping, 0, 0) != 0) return;\n', ''),
    (SLAB, 'a taken slot stays clean', '      best->CleanMask &= ~(1u << i);\n', ''),
    (SLAB, 'worker takes a live slot',
     '  dirty = best->FreeMask & ~best->CleanMask;', '  dirty = ~best->CleanMask;'),
    (SLAB, 'freed slab keeps its count', '  Slabs->DirtyFree -= CountBits(~Slab->CleanMask);\n', ''),
]


class PoolZeroReuse(unittest.TestCase):
    def run_with(self, windows, slab):
        with tempfile.TemporaryDirectory(prefix='pool-zero-') as tmp:
            tmp = Path(tmp)
            defines = re.findall(r'^#define ADMISSION_POOL_CLEAN_\w+ .*$', windows, re.M)
            (tmp / 'pool_zero.inc').write_text('\n'.join(defines) + '\n\n' +
                '\n\n'.join(function(windows, n) for n in NAMES))
            (tmp / 'slab.c').write_text(slab)
            exe = tmp / 'zero'
            subprocess.run(['clang', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-function', '-fsanitize=address,undefined',
                            '-I', str(tmp), '-I', str(RENDER / 'include'),
                            str(RENDER / 'tests/pool_zero_reuse_test.c'), str(tmp / 'slab.c'),
                            str(RENDER / 'src/render_pool_demand.c'), '-o', str(exe)], check=True)
            return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

    def test_reused_slots_read_zero(self):
        run = self.run_with(WINDOWS.read_text(), SLAB.read_text())
        self.assertEqual(run.returncode, 0, run.stderr[-1500:])

    def test_planted_faults_are_seen(self):
        for path, name, old, new in FAULTS:
            with self.subTest(name):
                text = {WINDOWS: WINDOWS.read_text(), SLAB: SLAB.read_text()}
                self.assertEqual(text[path].count(old), 1)
                text[path] = text[path].replace(old, new)
                run = self.run_with(text[WINDOWS], text[SLAB])
                self.assertNotEqual(run.returncode, 0)
                self.assertRegex(run.stderr, 'Assertion failed|Sanitizer')
                if os.environ.get('SHOW_FAULTS'):
                    print(name, '->', run.stderr.strip().splitlines()[0][:230])

    def test_worker_and_timer_reach_the_clearing(self):
        source = WINDOWS.read_text()
        self.assertIn('AdmissionPoolCleanAhead(pool);', function(source, 'AdmissionPoolReclaimWork'))
        self.assertIn('pool->Slabs.DirtyFree != 0ULL', function(source, 'AdmissionMemoryPoolUnlock'))


if __name__ == '__main__':
    unittest.main()
