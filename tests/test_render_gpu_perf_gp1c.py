"""WHAT REAL BUG OR INVARIANT WILL THIS TEST CATCH?

GP1c (GPU-THERM-2): the post-run ring gave temperatures of uncontrolled age (EXP2843 l05/l06), so the instrument must
(a) accumulate temp x target-state and power x target-state histograms at EVERY job completion, in the GP1 sample path
under JobTimingLock, with GP1's tick rule (gaps > 50 ms add no time), and (b) read the live fast-die words of HwDataA and
Globals read-only into a 16-entry ring at export time only (2-s GP1 throttle). Both receipts must be absent when
Wom1GpuPerfReceipt = 0, never written more often than GP1's export, and never write firmware memory. No behaviour change.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
BACKEND = ROOT / 'drivers/apple-agx/render-admission/src/backend_platform_windows.c'


def body(text, name):
    start = text.index(name)
    brace = text.index('{', start); depth = 1; end = brace + 1
    while depth:
        depth += (text[end] == '{') - (text[end] == '}'); end += 1
    return text[start:end]


class Gp1cReceipts(unittest.TestCase):
    def test_contract(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 't'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                            '-I' + str(ROOT / 'drivers/apple-agx/render-admission/include'),
                            str(ROOT / 'tests/gpu_perf_gp1c_test.c'), '-o', str(exe)], check=True)
            subprocess.run([str(exe)], check=True)

    def test_kmd_wiring(self):
        text = BACKEND.read_text()
        sample = body(text, 'static VOID AdmissionGpuPerfSampleWindows')
        lock = sample.index('KeAcquireSpinLock(&runtime->JobTimingLock')
        rel = sample.index('KeReleaseSpinLock(&runtime->JobTimingLock')
        hist = sample.index('AdmissionGpuPerfHistRecord(&runtime->GpuPerfHist, &sample);')
        self.assertLess(lock, hist); self.assertLess(hist, rel)
        self.assertIn('if (runtime->GpuPerfOff) return;', sample)
        export = body(text, 'static VOID AdmissionJobTimingExportWindows(')
        gp1 = export[export.index('if (!runtime->JobDiagnostics && !runtime->GpuPerfOff &&'):
                     export.index('if (!runtime->JobDiagnostics && runtime->PresentTsEnabled) {')]
        due = gp1.index('runtime->GpuPerfExportQpc = now;')
        live = gp1.index('AdmissionFastDieLiveRecord(&runtime->FastDieLive,')
        self.assertLess(due, live)                      # read only when an export is due (2 s)
        lk = gp1.index('KeAcquireSpinLock(&runtime->JobTimingLock')
        rl = gp1.index('KeReleaseSpinLock(&runtime->JobTimingLock')
        self.assertLess(lk, gp1.index('RtlCopyMemory(&runtime->GpuPerfHistSnapshot, &runtime->GpuPerfHist,'))
        self.assertLess(gp1.index('RtlCopyMemory(&runtime->GpuPerfHistSnapshot, &runtime->GpuPerfHist,'), rl)
        self.assertLess(rl, gp1.index('L"Wom1GpuPerfHist"'))
        self.assertIn('L"Wom1FastDieLive"', gp1)
        self.assertIn('AppleAgxInitdataMemoryRegionC', gp1)
        self.assertIn('AdmissionGpuPerfHistInitialize(&runtime->GpuPerfHist,', text)
        self.assertIn('AdmissionFastDieLiveInitialize(&runtime->FastDieLive);', text)


if __name__ == '__main__':
    unittest.main()


class Gp1cDecoder(unittest.TestCase):
    """The decoder's layout must be the C struct's: a C program built from render_gpu_perf_hist.h records known samples
    and writes both receipts; the decoder must read back exactly those cells and words."""
    def test_decoder_reads_the_c_layout(self):
        import sys as _s
        _s.path.insert(0, str(ROOT / 'tools'))
        import agx_gpu_perf_gp1c_decode as dec
        src = r'''
#include <stdio.h>
#include <string.h>
#include "render_gpu_perf_hist.h"
int main(int c, char **v) {
  static ADMISSION_GPU_PERF_HIST h; static ADMISSION_FAST_DIE_LIVE L; static unsigned char a[0x421c], g[0x9000];
  ADMISSION_GPU_PERF_SAMPLE x; unsigned long long ms = 24000ull; unsigned i; FILE *f; (void)c;
  AdmissionGpuPerfHistInitialize(&h, 24000000ull); AdmissionFastDieLiveInitialize(&L);
  memset(&x, 0, sizeof x);
  for (i = 0; i < 11; i++) { x.Qpc = 1000 * ms + i * 10 * ms; x.Pstates = 6u | (6u << 8); x.TempC = 91u; x.AvgPowerMw = 7600u; AdmissionGpuPerfHistRecord(&h, &x); }
  for (i = 0; i < 5; i++) { x.Qpc = 1200 * ms + i * 10 * ms; x.Pstates = 5u | (5u << 8); x.TempC = 92u; x.AvgPowerMw = 3000u; AdmissionGpuPerfHistRecord(&h, &x); }
  { unsigned w = 7500u; memcpy(a + 0x8b4, &w, 4); w = 1u; memcpy(g + 0x8a64, &w, 4); w = 3u; memcpy(g + 0x8a84, &w, 4); }
  AdmissionFastDieLiveRecord(&L, a, sizeof a, g, sizeof g, 42u);
  f = fopen(v[1], "wb"); fwrite(&h, sizeof h, 1, f); fclose(f);
  f = fopen(v[2], "wb"); fwrite(&L, sizeof L, 1, f); fclose(f);
  printf("%zu %zu\n", sizeof h, sizeof L); return 0; }
'''
        with tempfile.TemporaryDirectory() as d:
            c = Path(d) / 'w.c'; exe = Path(d) / 'w'; c.write_text(src)
            subprocess.run(['clang', '-std=c11', '-Wall', '-Werror', '-I' + str(ROOT / 'drivers/apple-agx/render-admission/include'),
                            str(c), '-o', str(exe)], check=True)
            r = subprocess.run([str(exe), str(Path(d) / 'h.bin'), str(Path(d) / 'l.bin')], capture_output=True, text=True, check=True)
            hs, ls = map(int, r.stdout.split())
            self.assertEqual(hs, dec.HIST_SIZE); self.assertEqual(ls, dec.LIVE_SIZE)
            h = dec.decode_hist((Path(d) / 'h.bin').read_bytes())
            self.assertEqual(h['samples'], 16); self.assertEqual(h['gaps'], 1)     # 1100 -> 1200 ms jump
            self.assertEqual(h['temp_ticks'][26][6], 100 * 24000)                # 91 C, 10 x 10 ms at target 6
            self.assertEqual(h['temp_ticks'][27][5], 40 * 24000)                 # 92 C, 4 x 10 ms at target 5
            self.assertEqual(h['power_ticks'][15][6], 100 * 24000)
            rows, drop = dec.table(h, 'temp', min_ms=30.0)
            self.assertEqual(drop, '92-93')
            L = dec.decode_live((Path(d) / 'l.bin').read_bytes())
            self.assertEqual(L['count'], 1)
            e = L['entries'][0]
            self.assertEqual((e['qpc'], e['A.release'], e['G.flag'], e['G.transfer']), (42, 7500, 1, 3))
