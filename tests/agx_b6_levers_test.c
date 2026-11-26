/* B6 levers (B8 TA core mask, A4 idle-off, B9 compute statistics) and the
 * A4 power-count instrument: the shared, KMD-free contracts. */
#include <assert.h>
#include <string.h>
#include "apple_agx_ta_core_mask.h"
#include "apple_agx_idle_off.h"
#include "apple_agx_fw_power_count.h"
#include "apple_agx_compute_stats.h"

static void put32(unsigned char *p, unsigned v) { memcpy(p, &v, 4); }
static unsigned get32(const unsigned char *p) { unsigned v; memcpy(&v, p, 4); return v; }
static void put64(unsigned char *p, unsigned long long v) { memcpy(p, &v, 8); }

/* J313 ID registers as EXP1317 read them: G13 (ID_VERSION[31:24] = 4), 8
 * cores per cluster, one cluster, CORE_MASK_0 0xfe (core 0 fused off). */
#define IDV 0x04000000u
#define CNT 0x00000808u
#define CLU 0x00001000u

static void ta_core_mask(void) {
  unsigned packed[2] = {9u, 9u};
  unsigned char ta[0x600];
  unsigned char before[sizeof(ta)];
  unsigned i;
  /* topology: only the one-cluster G13 model, no stray bits */
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(packed[0] == 0xfeu && packed[1] == 0u);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0x1feu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(packed[0] == 0u && packed[1] == 0u);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0u, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 1u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, 0x2000u, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(0x05000000u, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, 0) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  /* apply over the captured template form: only the two words change */
  assert(AppleAgxTaCoreMaskPacked(IDV, CNT, CLU, 0xfeu, 0u, packed) == APPLE_AGX_TA_CORE_MASK_OK);
  for (i = 0; i < sizeof(ta); ++i) ta[i] = (unsigned char)(i * 7u + 3u);
  put32(ta + 0xa8, 0xffffffffu); put32(ta + 0xac, 0xffffffffu);
  memcpy(before, ta, sizeof(ta));
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(get32(ta + 0xa8) == 0xfeu && get32(ta + 0xac) == 0u);
  for (i = 0; i < sizeof(ta); ++i)
    if (i < 0xa8 || i >= 0xb0) assert(ta[i] == before[i]);
  /* idempotent on the applied form */
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_OK);
  assert(get32(ta + 0xa8) == 0xfeu && get32(ta + 0xac) == 0u);
  /* layout guard: any other content writes nothing */
  put32(ta + 0xa8, 0x12345678u); put32(ta + 0xac, 0xffffffffu);
  memcpy(before, ta, sizeof(ta));
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT);
  assert(!memcmp(before, ta, sizeof(ta)));
  put32(ta + 0xa8, 0xfeu); put32(ta + 0xac, 0xffffffffu); /* half applied */
  assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_LAYOUT);
  /* short / missing object, empty mask */
  assert(AppleAgxTaCoreMaskApply(ta, 0xaf, packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT);
  assert(AppleAgxTaCoreMaskApply(0, sizeof(ta), packed) == APPLE_AGX_TA_CORE_MASK_REFUSE_OBJECT);
  {
    unsigned zero[2] = {0u, 0u};
    assert(AppleAgxTaCoreMaskApply(ta, sizeof(ta), zero) == APPLE_AGX_TA_CORE_MASK_REFUSE_TOPOLOGY);
  }
}

static void idle_off(void) {
  static unsigned char c[0x11200];
  memset(c, 0x5a, sizeof(c));
  put32(c + 0x1119c, 20u);
  assert(AgxIdleOffValid(1u) && AgxIdleOffValid(2u) && AgxIdleOffValid(100u));
  assert(!AgxIdleOffValid(0u) && !AgxIdleOffValid(101u) && !AgxIdleOffValid(5000u));
  assert(AgxIdleOffApply(c, sizeof(c), 2u) == 1u && get32(c + 0x1119c) == 2u);
  assert(c[0x1119b] == 0x5a && c[0x111a0] == 0x5a);
  assert(AgxIdleOffApply(c, sizeof(c), 2u) == 1u); /* already equal */
  assert(AgxIdleOffApply(c, sizeof(c), 5u) == 0u && get32(c + 0x1119c) == 2u); /* neither 20 nor 5 */
  put32(c + 0x1119c, 20u);
  assert(AgxIdleOffApply(c, sizeof(c), 0u) == 0u && get32(c + 0x1119c) == 20u);
  assert(AgxIdleOffApply(c, 0x1119f, 2u) == 0u && get32(c + 0x1119c) == 20u);
  assert(AgxIdleOffApply(0, sizeof(c), 2u) == 0u);
}

static unsigned char state[0x30], ring[0x100 * 0x40];
static unsigned reads, fail_at;
static unsigned rd(void *ctx, const volatile unsigned *a, unsigned *v) {
  (void)ctx; ++reads;
  if (fail_at && reads == fail_at) return 0;
  *v = *(const unsigned *)(const void *)a; return 1;
}
static void msg(unsigned slot, unsigned tag, unsigned long long t, unsigned off) {
  unsigned char *e = ring + slot * 0x40;
  memset(e, 0, 0x40); put32(e, tag); put64(e + 4, t); put32(e + 24, off);
}
static void util(unsigned slot, unsigned a, unsigned b, unsigned c, unsigned d) {
  unsigned char *e = ring + slot * 0x40;
  memset(e, 0, 0x40); put32(e, 4); put64(e + 4, 9); put32(e + 12, a); put32(e + 16, b); put32(e + 20, c); put32(e + 24, d);
}

static void power_count(void) {
  APPLE_AGX_FW_POWER_COUNT c;
  unsigned char ring_before[sizeof(ring)], state_before[sizeof(state)];
  AppleAgxFwPowerCountInit(&c);
  assert(c.Version == 2u && c.Bytes == 144u);
  /* [250, 3): wraps; on/off/state/utilization */
  msg(250, 3, 1000, 0); msg(251, 2, 400, 0); msg(252, 0xb, 0, 1); util(253, 100, 100, 0, 100);
  msg(254, 0xb, 0, 0); msg(255, 3, 2000, 0); msg(0, 2, 600, 0); msg(1, 0xd, 0, 0); msg(2, 3, 50, 0);
  put32(state + 0x00, 250); put32(state + 0x20, 3);
  memcpy(ring_before, ring, sizeof(ring)); memcpy(state_before, state, sizeof(state));
  assert(AppleAgxFwPowerCount(&c, state, ring, rd, 0) == 1u);
  assert(c.Scanned == 9u && c.PowerOff == 3u && c.PowerOn == 2u);
  assert(c.OnTimeSum == 3050u && c.OffTimeSum == 1000u);
  assert(c.LastOnTime == 50u && c.LastOffTime == 600u);
  assert(c.PowerState == 2u && c.PowerStateOff == 1u && c.Overflows == 0u);
  assert(c.Utilization == 1u && c.UtilLast[0] == 100u && c.UtilLast[2] == 0u && c.UtilLast[3] == 100u);
  assert(c.UtilNonzero[0] == 1u && c.UtilNonzero[1] == 1u && c.UtilNonzero[2] == 0u && c.UtilNonzero[3] == 1u);
  /* read-only */
  assert(!memcmp(ring_before, ring, sizeof(ring)) && !memcmp(state_before, state, sizeof(state)));
  /* nothing unread: no change but the call */
  put32(state + 0x00, 3);
  assert(AppleAgxFwPowerCount(&c, state, ring, rd, 0) == 1u && c.Scanned == 9u && c.Calls == 2u);
  /* full ring = overflow */
  put32(state + 0x00, 4); put32(state + 0x20, 3);
  assert(AppleAgxFwPowerCount(&c, state, ring, rd, 0) == 1u && c.Overflows == 1u);
  assert(c.Scanned == 9u + 255u);
  /* out of range / failed load */
  put32(state + 0x00, 0x100);
  assert(AppleAgxFwPowerCount(&c, state, ring, rd, 0) == 0u && c.Failures == 1u);
  put32(state + 0x00, 250); put32(state + 0x20, 3); reads = 0; fail_at = 4;
  assert(AppleAgxFwPowerCount(&c, state, ring, rd, 0) == 0u && c.Failures == 2u);
  fail_at = 0;
  assert(AppleAgxFwPowerCount(&c, 0, ring, rd, 0) == 0u && c.Failures == 3u);
}

static void compute_stats(void) {
  APPLE_AGX_COMPUTE_STATS_RECEIPT r;
  static unsigned char global[0x1180], side[0x200];
  memset(&r, 0, sizeof(r));
  global[0] = 1; global[0x17f] = 2; global[0x180] = 3; global[0x10ff] = 4;
  side[3] = 9; side[0x17f] = 1; side[0x180] = 7; /* 0x180 is the stamp: not scanned */
  AppleAgxComputeStatsSample(&r, 1u, 0x1503ff0000ULL, global, sizeof(global), side);
  assert(r.Version == 1u && r.Bytes == 48u && r.Mode == 1u && r.Samples == 1u);
  assert(r.GlobalNonzero == 4u && r.GlobalEnd == 0x1100u && r.GlobalBytes == 0x1180u);
  assert(r.PrivateNonzero == 2u && r.PrivateEnd == 0x180u && r.PrivateBytes == 0x180u);
  assert(r.GlobalGpuAddress == 0x1503ff0000ULL);
  AppleAgxComputeStatsSample(&r, 0u, 0ULL, 0, sizeof(global), 0);
  assert(r.Samples == 2u && r.GlobalBytes == 0u && r.GlobalNonzero == 0u && r.GlobalEnd == 0u);
  assert(r.PrivateBytes == 0u && r.PrivateNonzero == 0u);
}

int main(void) {
  ta_core_mask();
  idle_off();
  power_count();
  compute_stats();
  return 0;
}
