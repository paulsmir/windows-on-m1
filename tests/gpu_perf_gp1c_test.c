/* GP1c (GPU-THERM-2, instrument only): (a) joint histograms temp_c x target state and avg_power x target state at
 * every job completion, ticks attributed like the GP1 state histogram (interval since the previous sample, gaps
 * > 50 ms excluded); (b) Wom1FastDieLive: the live fast-die words of HwDataA and Globals, read-only, ring of 16. */
#include <assert.h>
#include <string.h>
#include "render_gpu_perf_hist.h"
static ADMISSION_GPU_PERF_SAMPLE s(unsigned long long qpc, unsigned target, unsigned temp, unsigned mw) {
  ADMISSION_GPU_PERF_SAMPLE x; memset(&x, 0, sizeof x); x.Qpc = qpc; x.Pstates = 6u | (target << 8); x.TempC = temp; x.AvgPowerMw = mw; return x; }
static void wr(unsigned char *p, unsigned o, unsigned v) { memcpy(p + o, &v, 4); }
int main(void) {
  static ADMISSION_GPU_PERF_HIST h; ADMISSION_GPU_PERF_SAMPLE x;
  const unsigned long long F = 24000000ull, ms = F / 1000u;
  AdmissionGpuPerfHistInitialize(&h, F);
  assert(h.Version == ADMISSION_GPU_PERF_HIST_VERSION && h.Bytes == sizeof h);
  /* bucket edges: <40 -> 0, 40..41 -> 1, 98..99 -> 30, >=100 -> 31; power 0..499 -> 0, 9500..9999 -> 19, >=10000 -> 20 */
  assert(AdmissionGpuPerfTempBucket(39u) == 0u && AdmissionGpuPerfTempBucket(40u) == 1u && AdmissionGpuPerfTempBucket(41u) == 1u);
  assert(AdmissionGpuPerfTempBucket(91u) == 26u && AdmissionGpuPerfTempBucket(92u) == 27u);
  assert(AdmissionGpuPerfTempBucket(99u) == 30u && AdmissionGpuPerfTempBucket(100u) == 31u && AdmissionGpuPerfTempBucket(0xffffffffu) == 31u);
  assert(AdmissionGpuPerfPowerBucket(0u) == 0u && AdmissionGpuPerfPowerBucket(499u) == 0u && AdmissionGpuPerfPowerBucket(500u) == 1u);
  assert(AdmissionGpuPerfPowerBucket(9999u) == 19u && AdmissionGpuPerfPowerBucket(10000u) == 20u && AdmissionGpuPerfPowerBucket(0xffffffffu) == 20u);
  /* ticks: the first sample adds a count but no time; then 10 ms at target 6 / 91 C / 7.6 W; a 60 ms gap adds none */
  x = s(1000u * ms, 6u, 91u, 7600u); AdmissionGpuPerfHistRecord(&h, &x);
  x = s(1010u * ms, 6u, 91u, 7600u); AdmissionGpuPerfHistRecord(&h, &x);
  x = s(1070u * ms, 5u, 92u, 3000u); AdmissionGpuPerfHistRecord(&h, &x);
  x = s(1075u * ms, 5u, 92u, 3000u); AdmissionGpuPerfHistRecord(&h, &x);
  assert(h.Samples == 4u && h.Gaps == 1u && h.Invalid == 0u);
  assert(h.TempCount[26][6] == 2u && h.TempTicks[26][6] == 10u * ms);
  assert(h.TempCount[27][5] == 2u && h.TempTicks[27][5] == 5u * ms);
  assert(h.PowerCount[15][6] == 2u && h.PowerTicks[15][6] == 10u * ms && h.PowerTicks[6][5] == 5u * ms);
  /* a target state outside 0..6 is counted as invalid and adds nothing */
  x = s(1076u * ms, 9u, 92u, 3000u); AdmissionGpuPerfHistRecord(&h, &x); assert(h.Invalid == 1u && h.Samples == 5u);
  AdmissionGpuPerfHistRecord(0, &x); AdmissionGpuPerfHistRecord(&h, 0);
  /* live words: read-only from both objects, ring of 16, short objects -> Invalid, no write to either object */
  {
    static unsigned char a[0x421c], g[0x9000], a0[sizeof a], g0[sizeof g]; static ADMISSION_FAST_DIE_LIVE L; unsigned i;
    wr(a, 0x8b4, 7500u); wr(a, 0x908, 9880u); wr(a, 0x8b8, 0xffffff24u); wr(a, 0x1c4, 88u); wr(a, 0x2c, 5u); wr(a, 0x30, 6u);
    wr(g, 0x8a64, 1u); wr(g, 0x8a68, 9880u); wr(g, 0x8a6c, 7500u); wr(g, 0x8a70, 0xffffff24u); wr(g, 0x8a74, 7u);
    wr(g, 0x8a78, 0x40a00000u); wr(g, 0x8a7c, 0x3fcccccdu); wr(g, 0x8a80, 0x3f000000u); wr(g, 0x8a84, 3u); wr(g, 0x8a88, 1u);
    memcpy(a0, a, sizeof a); memcpy(g0, g, sizeof g);
    AdmissionFastDieLiveInitialize(&L); assert(L.Version == ADMISSION_FAST_DIE_LIVE_VERSION && L.Bytes == sizeof L);
    for (i = 0; i < 20u; i++) assert(AdmissionFastDieLiveRecord(&L, a, sizeof a, g, sizeof g, 100u + i));
    assert(L.Count == 20u && !memcmp(a, a0, sizeof a) && !memcmp(g, g0, sizeof g));
    { const ADMISSION_FAST_DIE_LIVE_ENTRY *e = &L.Ring[(L.Count - 1u) % ADMISSION_FAST_DIE_LIVE_RING];
      assert(e->Qpc == 119u && e->HwdataA[0] == 7500u && e->HwdataA[1] == 9880u && e->HwdataA[2] == 0xffffff24u && e->HwdataA[3] == 88u);
      assert(e->HwdataA[4] == 5u && e->HwdataA[5] == 6u);
      assert(e->Globals[0] == 1u && e->Globals[1] == 9880u && e->Globals[2] == 7500u && e->Globals[3] == 0xffffff24u && e->Globals[4] == 7u);
      assert(e->Globals[5] == 0x40a00000u && e->Globals[6] == 0x3fcccccdu && e->Globals[7] == 0x3f000000u && e->Globals[8] == 3u && e->Globals[9] == 1u); }
    assert(!AdmissionFastDieLiveRecord(&L, a, 0x900u, g, sizeof g, 1u) && L.Invalid == 1u && L.Count == 20u);
    assert(!AdmissionFastDieLiveRecord(&L, a, sizeof a, g, 0x8a88u, 1u) && L.Invalid == 2u);
    assert(!AdmissionFastDieLiveRecord(&L, 0, sizeof a, g, sizeof g, 1u) && L.Invalid == 3u);
  }
  return 0;
}
