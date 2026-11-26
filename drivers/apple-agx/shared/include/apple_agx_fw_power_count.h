#ifndef APPLE_AGX_FW_POWER_COUNT_H
#define APPLE_AGX_FW_POWER_COUNT_H

#include "apple_agx_fw_rx_receipt.h"

/* A4 instrument (B6 audit 2026-11-26), receipt only. Wom1FwPower is
 * exported with the GP1 receipts, without Wom1JobDiagnostics.
 *
 * The firmware reports its own SGX power gating on the stats channel
 * (drm/asahi fw/channels.rs StatsMsg, V13_5; 0x40-byte entries with a u32
 * tag and the payload at +4):
 * - tag 2 PowerOn {off_time: U64}: the GPU powers up after being off for
 *   off_time;
 * - tag 3 PowerOff {on_time: U64}: it powers off after being on for
 *   on_time;
 * - tag 0xb PowerState {..., poweroff u32 at +24};
 * - tag 4 Utilization {timestamp U64, util1..util4 u32 at +12..+24}: the
 *   last values and, per channel, how many messages carried a non-zero value
 *   (B9: EXP2733 showed one channel at 0 under load).
 *
 * Wom1FwRx is only a histogram of the last 256 ring entries (and only with
 * JobDiagnostics), so it cannot give a rate. This counts every message the
 * drain consumes, cumulatively, before the drain moves the read pointer:
 * the entries [read, write) of the stats ring.
 *
 * The sums of off_time / on_time give the gated fraction in firmware time
 * units (raw, not converted).
 *
 * Limitation: the drain runs after jobs. A ring that fills during a long idle
 * gap (256 entries) loses messages and is counted in Overflows.
 *
 * Read-only: every load goes through ReadU32, and nothing is written. */
#define APPLE_AGX_FW_POWER_COUNT_VERSION 2u
#define APPLE_AGX_FW_POWER_TAG_ON 0x2u
#define APPLE_AGX_FW_POWER_TAG_OFF 0x3u
#define APPLE_AGX_FW_POWER_TAG_STATE 0xbu
#define APPLE_AGX_FW_POWER_TAG_UTIL 0x4u

typedef struct _APPLE_AGX_FW_POWER_COUNT {
  unsigned int Version, Bytes;
  unsigned long long Calls, Scanned, Failures, Overflows;
  unsigned long long PowerOn, PowerOff, PowerState, PowerStateOff;
  unsigned long long OffTimeSum, OnTimeSum, LastOffTime, LastOnTime;
  unsigned long long Utilization;
  unsigned int UtilLast[4], UtilNonzero[4];
} APPLE_AGX_FW_POWER_COUNT;

typedef char apple_agx_fw_power_count_size[
    sizeof(APPLE_AGX_FW_POWER_COUNT) == 144u ? 1 : -1];

static inline void AppleAgxFwPowerCountInit(APPLE_AGX_FW_POWER_COUNT *c) {
  unsigned char *b = (unsigned char *)c;
  unsigned int n = (unsigned int)sizeof(*c);
  if (!c) return;
  while (n--) *b++ = 0u;
  c->Version = APPLE_AGX_FW_POWER_COUNT_VERSION;
  c->Bytes = (unsigned int)sizeof(*c);
}

static inline unsigned int AppleAgxFwPowerRd(APPLE_AGX_FW_RX_READ_U32 rd,
    void *ctx, const volatile unsigned char *base, unsigned int off,
    unsigned int *v) {
  return rd(ctx, (const volatile unsigned int *)(base + off), v);
}

static inline unsigned int AppleAgxFwPowerRd64(APPLE_AGX_FW_RX_READ_U32 rd,
    void *ctx, const volatile unsigned char *base, unsigned int off,
    unsigned long long *v) {
  unsigned int lo = 0u, hi = 0u;
  if (!rd(ctx, (const volatile unsigned int *)(base + off), &lo) ||
      !rd(ctx, (const volatile unsigned int *)(base + off + 4u), &hi))
    return 0u;
  *v = (unsigned long long)lo | ((unsigned long long)hi << 32);
  return 1u;
}

/* Counts the unread stats entries. Returns 1 when every load succeeded. */
static inline unsigned int AppleAgxFwPowerCount(APPLE_AGX_FW_POWER_COUNT *c,
    const volatile unsigned char *StatsState,
    const volatile unsigned char *StatsRing,
    APPLE_AGX_FW_RX_READ_U32 ReadU32, void *Context) {
  unsigned int read = 0u, write = 0u, slot;
  if (!c || c->Version != APPLE_AGX_FW_POWER_COUNT_VERSION) return 0u;
  ++c->Calls;
  if (!StatsState || !StatsRing || !ReadU32 ||
      !AppleAgxFwPowerRd(ReadU32, Context, StatsState,
          APPLE_AGX_FW_RX_READ_OFFSET, &read) ||
      !AppleAgxFwPowerRd(ReadU32, Context, StatsState,
          APPLE_AGX_FW_RX_WRITE_OFFSET, &write) ||
      read >= APPLE_AGX_FW_RX_STATS_ENTRIES ||
      write >= APPLE_AGX_FW_RX_STATS_ENTRIES) {
    ++c->Failures;
    return 0u;
  }
  /* full: the firmware may have dropped messages since the last drain */
  if ((write + 1u) % APPLE_AGX_FW_RX_STATS_ENTRIES == read) ++c->Overflows;
  for (slot = read; slot != write;
       slot = (slot + 1u) % APPLE_AGX_FW_RX_STATS_ENTRIES) {
    const unsigned int at = slot * APPLE_AGX_FW_RX_STATS_ENTRY_BYTES;
    unsigned int tag = 0u, off = 0u;
    unsigned long long t = 0ull;
    if (!AppleAgxFwPowerRd(ReadU32, Context, StatsRing, at, &tag)) {
      ++c->Failures;
      return 0u;
    }
    ++c->Scanned;
    if (tag == APPLE_AGX_FW_POWER_TAG_ON || tag == APPLE_AGX_FW_POWER_TAG_OFF) {
      if (!AppleAgxFwPowerRd64(ReadU32, Context, StatsRing, at + 4u, &t)) {
        ++c->Failures;
        return 0u;
      }
      if (tag == APPLE_AGX_FW_POWER_TAG_ON) {
        ++c->PowerOn; c->OffTimeSum += t; c->LastOffTime = t;
      } else {
        ++c->PowerOff; c->OnTimeSum += t; c->LastOnTime = t;
      }
    } else if (tag == APPLE_AGX_FW_POWER_TAG_UTIL) {
      unsigned int i, u = 0u;
      ++c->Utilization;
      for (i = 0u; i < 4u; ++i) {
        if (!AppleAgxFwPowerRd(ReadU32, Context, StatsRing, at + 12u + 4u * i, &u)) {
          ++c->Failures;
          return 0u;
        }
        c->UtilLast[i] = u;
        if (u) ++c->UtilNonzero[i];
      }
    } else if (tag == APPLE_AGX_FW_POWER_TAG_STATE) {
      ++c->PowerState;
      if (!AppleAgxFwPowerRd(ReadU32, Context, StatsRing, at + 24u, &off)) {
        ++c->Failures;
        return 0u;
      }
      if (off) ++c->PowerStateOff;
    }
  }
  return 1u;
}

#endif
