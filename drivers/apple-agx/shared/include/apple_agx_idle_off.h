#ifndef APPLE_AGX_IDLE_OFF_H
#define APPLE_AGX_IDLE_OFF_H

/* A4 (B6 audit 2026-11-26; default absent: REG_DWORD Wom1IdleOffMs, 1..100).
 *
 * Globals (m1n1 InitData_RegionC) idle_off_delay_ms is the time the firmware
 * keeps the GPU powered after its last work, before it power-gates SGX
 * itself. The PMGR GFX domain stays on in all three stacks; the gating is
 * firmware-internal.
 * - Asahi writes 2 (hw/mod.rs:608 apple,idle-off-delay-ms default 2). It
 *   re-stores the word, an AtomicU32, on every submission
 *   (gpu.rs:1270-1281 update_globals; 5000 under KeepGpuPowered), so the
 *   firmware reads it live.
 * - macOS 15.7.8 initdata: 2 (INITDATA-DIFF-13.5).
 * - Ours: 20 since EXP1100 (apple_agx_regionc.c). EXP1099 measured that a job
 *   kicked after more than 2 ms of idle ended TA ~310 us later (power-up),
 *   and DWM idles 7-12 ms between frames.
 *
 * This lever writes the requested value into the RegionC copy after the
 * profile copy and before the firmware starts. It is one variable for the A4
 * measurement (Wom1FwPower power-off counts, heat, first-job latency). The
 * managed form (a policy that sets the word live, as Asahi's update_globals
 * can) is the A4 design and waits on this measurement.
 *
 * Layout, per firmware version: G13 / V13_5 offset 0x1119c (m1n1
 * initdata.py; the same offset as APPLE_AGX_REGIONC_J313_IDLE_OFF_DELAY_OFFSET
 * in apple_agx_regionc.c). Another firmware needs its own entry.
 *
 * Guard: the live word must hold the profile value (20) or already the
 * requested value; anything else writes nothing. Byte stores only. */
#define AGX_REGIONC_IDLE_OFF_DELAY 0x1119cu
#define AGX_IDLE_OFF_PROFILE_MS 20u
#define AGX_IDLE_OFF_MIN_MS 1u
#define AGX_IDLE_OFF_MAX_MS 100u

static inline unsigned char AgxIdleOffValid(unsigned int ms) {
  return ms >= AGX_IDLE_OFF_MIN_MS && ms <= AGX_IDLE_OFF_MAX_MS ? 1u : 0u;
}

static inline unsigned int AgxIdleOffRd(const unsigned char *p) {
  return (unsigned int)p[0] | ((unsigned int)p[1] << 8) |
      ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24);
}

/* 1: written (or already equal); 0: nothing written. */
static inline unsigned char AgxIdleOffApply(void *c, unsigned long long c_bytes,
                                            unsigned int ms) {
  unsigned char *p = (unsigned char *)c;
  unsigned int now, j;
  if (p == 0 || !AgxIdleOffValid(ms) ||
      c_bytes < (unsigned long long)AGX_REGIONC_IDLE_OFF_DELAY + 4ull)
    return 0u;
  now = AgxIdleOffRd(p + AGX_REGIONC_IDLE_OFF_DELAY);
  if (now != AGX_IDLE_OFF_PROFILE_MS && now != ms) return 0u;
  for (j = 0u; j < 4u; ++j)
    p[AGX_REGIONC_IDLE_OFF_DELAY + j] = (unsigned char)(ms >> (8u * j));
  return 1u;
}

#endif
