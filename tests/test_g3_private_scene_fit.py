"""Wom1PrivateSceneFit: a cached private scene whose storage fits serves an
ACQUIRE of another render size, also beside a running job.

The invariants are listed in tests/g3_private_scene_fit.c (real escape, graph,
client and m1n1 broker). Here also: the size rule is what the switch turns on,
the registry value is read at every export, not only when a process starts.
"""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

import g3_vidmm_replay as replay
from test_g3_retained_slots import m1n1_source

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'drivers/apple-agx/render-admission/src'
SHARED = ROOT / 'drivers/apple-agx/shared'
G3 = ('AdmissionG3AllocateNode', 'AdmissionG3FreeNode', 'AdmissionGpuvaG3FindProcess',
      'AdmissionG3BootstrapRoot', 'AdmissionG3PreparePrivateStorageObserved',
      'AdmissionG3PrivateFreeExtent', 'AdmissionG3PrivateMapExtentObserved',
      'AdmissionG3PrivateMapExtent', 'AdmissionG3PrivateTables',
      'AdmissionG3PrivateReleaseScene', 'AdmissionG3PrivateCacheScene',
      'AdmissionG3PrivateTrimCache', 'AdmissionG3PrivateCachedScene',
      'AdmissionG3PrivateReuseScene', 'AdmissionG3PrivateEvictCached',
      'AdmissionG3PrivateIdleScene', 'AdmissionG3PrivateSceneInRun', 'AdmissionG3PrivateGrownVictim',
      'AdmissionG3PrivateEvictPressure', 'AdmissionG3PrivateSlotClear',
      'AdmissionG3PrivateSlotPreempted', 'AdmissionG3PrivateSlotCancelled',
      'AdmissionG3PrivateReap', 'AdmissionGpuvaG3PrivateReset',
      'AdmissionGpuvaG3PrivateReported', 'AdmissionG3TvbUnmapPages',
      'AdmissionG3TvbReturnLeases', 'AdmissionG3TvbRelease',
      'AdmissionGpuvaG3PrivateRetireContext', 'AdmissionG3PrivateDestroyStorage',
      'AdmissionG3CapturePrivateFailure', 'AdmissionG3NotePrivateHeap',
      'AdmissionG3PrivateMayWait', 'AdmissionG3PrivatePoolStep', 'AdmissionG3GrowPrivateHeap',
      'AdmissionG3ManagerWord', 'AdmissionG3TvbUsedPages', 'AdmissionG3TvbTargetFor',
      'AdmissionG3TvbNowMs', 'AdmissionG3TvbWantsIdle', 'AdmissionG3TvbEnsureLeaf',
      'AdmissionG3TvbMapBlock', 'AdmissionG3TvbMapBlocks', 'AdmissionG3TvbNoteGrowth', 'AdmissionG3TvbGrow', 'AdmissionG3SnapshotProcesses',
      'AdmissionG4PrivateGeometry', 'AdmissionGpuvaG3PrivateEscape')
RECEIPTS = ('AdmissionRecordG3PrivateFailure', 'AdmissionRecordG3PrivateProcesses',
            'AdmissionRecordG3PrivatePressure', 'AdmissionRecordG3PrivateHeaps')
STUBS = r'''
static bool gpuva_capacity_reported = true;
static BOOLEAN AdmissionMemoryPoolTvbStock(ADMISSION_CONTEXT *a, ULONGLONG n) {(void)a;(void)n;return FALSE;}
static VOID AdmissionMemoryPoolTvbStockEnd(ADMISSION_CONTEXT *a) {(void)a;}
'''


class PrivateSceneFit(unittest.TestCase):
    def run_case(self, mode):
        m1n1 = m1n1_source()
        if m1n1 is None:
            self.skipTest('m1n1_windows is uninitialized (set AGX_M1N1_SOURCE); '
                          'never replace the real broker with a stub')
        src = m1n1 / 'src'
        g3 = (SRC / 'gpuva_g3_windows.c').read_text()
        receipts = (SRC / 'receipts.c').read_text()
        platform = (src / 'hv_agx_retained_platform.c').read_text()
        parts = ['#include "g3_vidmm_replay_shim.h"\n', STUBS]
        private = (SRC / 'gpuva_g3_private.h').read_text().replace('static inline ', 'static ')
        parts += [replay.body(private, n) + '\n' for n in (
            'AdmissionG3AttachPrivateLeaves', 'AdmissionG3PrivateLeafSet')]
        parts += [replay.body(receipts, n) + '\n' for n in RECEIPTS]
        parts += [l+'\n' for l in g3.splitlines() if l.startswith('#define ADMISSION_G3_PRIVATE_POOL_')]
        parts += [f'#line 1 "{n}"\n' + replay.body(g3, n) + '\n' for n in G3]
        parts += [replay.body(platform, n) + '\n' for n in ('translate_guest', 'gpuva_execute')]
        parts.append('#include "g3_private_scene_fit.c"\n')
        with tempfile.TemporaryDirectory(prefix='scene-fit-') as tmp:
            d = Path(tmp)
            shutil.copytree(src, d / 'm1n1/src')
            (d / 'drivers/apple-agx').mkdir(parents=True)
            (d / 'drivers/apple-agx/shared').symlink_to(SHARED.resolve())
            src = d / 'm1n1/src'
            (d / 'case.c').write_text('\n'.join(parts))
            subprocess.run([os.environ.get('CC', 'clang'), '-std=gnu11', '-O1', '-g',
                '-Wno-unused-function', '-Wno-multichar', '-fsanitize=address,undefined',
                '-fno-sanitize-recover=all', '-I' + str(ROOT / 'tests'), '-I' + str(src),
                '-I' + str(SHARED / 'include'), '-idirafter', str(SRC.parent / 'include'),
                str(d / 'case.c'), str(SHARED / 'src/apple_agx_gpuva_g3_graph.c'),
                str(SHARED / 'src/apple_agx_gpuva_broker_v5_client.c'),
                *(str(src / n) for n in ('hv_agx_gpuva_v5.c', 'hv_agx_gpuva_v5_mmio.c',
                                         'hv_agx_retained_backing.c', 'hv_agx_retained_tables.c')),
                '-o', str(d / 'case')], check=True, timeout=120)
            ran = subprocess.run([str(d / 'case'), mode], capture_output=True, text=True,
                                 timeout=110, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))
            self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
            self.assertIn('private scene fit: PASS', ran.stdout)

    def test_beside_a_job_that_ends(self):
        self.run_case('end')

    def test_beside_a_job_that_fails(self):
        self.run_case('fail')

    def test_mip_chains_keep_the_full_size_scene(self):
        self.run_case('chains')

    def test_window_of_multisampled_scenes(self):
        self.run_case('burst')

    def test_window_with_unknown_clusters(self):
        self.run_case('unknown')

    def test_switch_is_read_live(self):
        g3 = (SRC / 'gpuva_g3_windows.c').read_text()
        for name in ('AdmissionDdiCreateProcess', 'AdmissionGpuvaG3PagingIndexExport'):
            text = replay.body(g3, name)
            self.assertIn('L"Wom1PrivateSceneFit"', text)
            self.assertIn('state->SceneFit.On = sceneFit ? 1u : 0u;', text)


if __name__ == '__main__':
    unittest.main()
