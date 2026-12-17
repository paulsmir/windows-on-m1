#ifndef APPLE_AGX_RENDER_GPU_PERF_HIST_H
#define APPLE_AGX_RENDER_GPU_PERF_HIST_H
/* GP1c receipts (GPU-THERM-2, instrument only, no behaviour change).
 *
 * Wom1GpuPerfHist: two joint histograms accumulated from the same HwDataA
 * sample as Wom1GpuPerf at every job completion (under JobTimingLock):
 * temp_c bucket x target state and avg_power_mw bucket x target state, counts
 * and ticks. Ticks follow GP1's rule: the QPC interval since the previous
 * sample goes to this sample's cell; an interval longer than
 * ADMISSION_GPU_PERF_GAP_MS adds no time (it is counted as a gap). The delta
 * of two snapshots gives one run's table, free of the post-run ring's
 * sampling age (EXP2843 l05/l06).
 *
 * Wom1FastDieLive: the live fast-die words of HwDataA and of Globals
 * (RegionC; macOS's run-time fast-die object, base 0x89c0) read at export
 * time (GP1's 2-s throttle), ring of 16. Plain loads, nothing is written.
 * Plain C types only (KMD header). */
#include "render_gpu_perf.h"

#define ADMISSION_GPU_PERF_HIST_VERSION 1u
/* temp: [0] < 40 C, [1..30] 40..99 C in 2-C steps, [31] >= 100 C */
#define ADMISSION_GPU_PERF_TEMP_BUCKETS 32u
/* power: [0..19] 0..9999 mW in 500-mW steps, [20] >= 10 W */
#define ADMISSION_GPU_PERF_POWER_BUCKETS 21u
/* target states 0..6 (J313: 1..6 used) */
#define ADMISSION_GPU_PERF_HIST_STATES 7u

typedef struct _ADMISSION_GPU_PERF_HIST {
  unsigned int Version, Bytes, Samples, Invalid;
  unsigned int Gaps, Reserved;
  unsigned long long QpcFrequency, LastQpc;
  unsigned long long TempTicks[ADMISSION_GPU_PERF_TEMP_BUCKETS][ADMISSION_GPU_PERF_HIST_STATES];
  unsigned int TempCount[ADMISSION_GPU_PERF_TEMP_BUCKETS][ADMISSION_GPU_PERF_HIST_STATES];
  unsigned long long PowerTicks[ADMISSION_GPU_PERF_POWER_BUCKETS][ADMISSION_GPU_PERF_HIST_STATES];
  unsigned int PowerCount[ADMISSION_GPU_PERF_POWER_BUCKETS][ADMISSION_GPU_PERF_HIST_STATES];
} ADMISSION_GPU_PERF_HIST;

static inline void AdmissionGpuPerfHistInitialize(ADMISSION_GPU_PERF_HIST *Hist,
                                                    unsigned long long QpcFrequency) {
  unsigned char *bytes = (unsigned char *)Hist;
  unsigned int index;
  if (Hist == 0) return;
  for (index = 0u; index < sizeof(*Hist); ++index) bytes[index] = 0u;
  Hist->Version = ADMISSION_GPU_PERF_HIST_VERSION;
  Hist->Bytes = (unsigned int)sizeof(*Hist);
  Hist->QpcFrequency = QpcFrequency;
}

static inline unsigned int AdmissionGpuPerfTempBucket(unsigned int TempC) {
  if (TempC < 40u) return 0u;
  if (TempC >= 100u) return ADMISSION_GPU_PERF_TEMP_BUCKETS - 1u;
  return 1u + (TempC - 40u) / 2u;
}

static inline unsigned int AdmissionGpuPerfPowerBucket(unsigned int Mw) {
  if (Mw >= 10000u) return ADMISSION_GPU_PERF_POWER_BUCKETS - 1u;
  return Mw / 500u;
}

static inline void AdmissionGpuPerfHistRecord(ADMISSION_GPU_PERF_HIST *Hist,
                                                const ADMISSION_GPU_PERF_SAMPLE *Sample) {
  unsigned int target, t, p;
  unsigned long long previous, limit, dt;
  if (Hist == 0 || Sample == 0) return;
  previous = Hist->LastQpc;
  ++Hist->Samples;
  Hist->LastQpc = Sample->Qpc;
  target = (Sample->Pstates >> 8) & 0xffu;
  if (target >= ADMISSION_GPU_PERF_HIST_STATES) {
    ++Hist->Invalid;
    return;
  }
  t = AdmissionGpuPerfTempBucket(Sample->TempC);
  p = AdmissionGpuPerfPowerBucket(Sample->AvgPowerMw);
  ++Hist->TempCount[t][target];
  ++Hist->PowerCount[p][target];
  if (previous == 0ull || Sample->Qpc <= previous) return;
  dt = Sample->Qpc - previous;
  limit = Hist->QpcFrequency * ADMISSION_GPU_PERF_GAP_MS / 1000u;
  if (dt > limit) {
    ++Hist->Gaps;
    return;
  }
  Hist->TempTicks[t][target] += dt;
  Hist->PowerTicks[p][target] += dt;
}

#define ADMISSION_FAST_DIE_LIVE_VERSION 1u
#define ADMISSION_FAST_DIE_LIVE_RING 16u
/* HwDataA words: release 0x8b4, target 0x908, offset 0x8b8, temp_c 0x1c4,
 * actual pstate 0x2c, target pstate 0x30. */
#define ADMISSION_FAST_DIE_LIVE_A_WORDS 6u
/* Globals words (macOS run-time object, base 0x89c0): flag 0x8a64, target
 * 0x8a68, release 0x8a6c, analog_offset 0x8a70, targetDelta 0x8a74, Kp 0x8a78,
 * Ki 0x8a7c, control 0x8a80, transfer 0x8a84, override 0x8a88. */
#define ADMISSION_FAST_DIE_LIVE_G_WORDS 10u
#define ADMISSION_FAST_DIE_LIVE_A_MIN_BYTES 0x90cu
#define ADMISSION_FAST_DIE_LIVE_G_MIN_BYTES 0x8a8cu

typedef struct _ADMISSION_FAST_DIE_LIVE_ENTRY {
  unsigned long long Qpc;
  unsigned int HwdataA[ADMISSION_FAST_DIE_LIVE_A_WORDS];
  unsigned int Globals[ADMISSION_FAST_DIE_LIVE_G_WORDS];
} ADMISSION_FAST_DIE_LIVE_ENTRY;

typedef struct _ADMISSION_FAST_DIE_LIVE {
  unsigned int Version, Bytes, Count, Invalid;
  ADMISSION_FAST_DIE_LIVE_ENTRY Ring[ADMISSION_FAST_DIE_LIVE_RING];
} ADMISSION_FAST_DIE_LIVE;

static inline void AdmissionFastDieLiveInitialize(ADMISSION_FAST_DIE_LIVE *Live) {
  unsigned char *bytes = (unsigned char *)Live;
  unsigned int index;
  if (Live == 0) return;
  for (index = 0u; index < sizeof(*Live); ++index) bytes[index] = 0u;
  Live->Version = ADMISSION_FAST_DIE_LIVE_VERSION;
  Live->Bytes = (unsigned int)sizeof(*Live);
}

/* 1: one entry recorded. 0: a missing or short object (counted in Invalid). */
static inline int AdmissionFastDieLiveRecord(ADMISSION_FAST_DIE_LIVE *Live,
                                               const volatile void *HwdataA, unsigned long long ALength,
                                               const volatile void *Globals, unsigned long long GLength,
                                               unsigned long long Qpc) {
  static const unsigned int a_off[ADMISSION_FAST_DIE_LIVE_A_WORDS] = {
      0x8b4u, 0x908u, 0x8b8u, ADMISSION_GPU_PERF_HWDATAA_TEMP_C,
      ADMISSION_GPU_PERF_HWDATAA_ACTUAL_PSTATE, ADMISSION_GPU_PERF_HWDATAA_TGT_PSTATE};
  const volatile unsigned char *a = (const volatile unsigned char *)HwdataA;
  const volatile unsigned char *g = (const volatile unsigned char *)Globals;
  ADMISSION_FAST_DIE_LIVE_ENTRY *e;
  unsigned int i;
  if (Live == 0) return 0;
  if (a == 0 || g == 0 || ALength < ADMISSION_FAST_DIE_LIVE_A_MIN_BYTES ||
      GLength < ADMISSION_FAST_DIE_LIVE_G_MIN_BYTES) {
    ++Live->Invalid;
    return 0;
  }
  e = &Live->Ring[Live->Count % ADMISSION_FAST_DIE_LIVE_RING];
  e->Qpc = Qpc;
  for (i = 0u; i < ADMISSION_FAST_DIE_LIVE_A_WORDS; ++i) e->HwdataA[i] = AdmissionGpuPerfLoad32(a, a_off[i]);
  for (i = 0u; i < ADMISSION_FAST_DIE_LIVE_G_WORDS; ++i) e->Globals[i] = AdmissionGpuPerfLoad32(g, 0x8a64u + 4u * i);
  ++Live->Count;
  return 1;
}

#endif /* APPLE_AGX_RENDER_GPU_PERF_HIST_H */
