/* SPDX-License-Identifier: MIT */
/*
 * Receive-path timing receipts (next package; the 89-145 ms gaps about 1 s apart of EXP2738
 * that persist with the WLAN firmware halted).  Localises a gap: if the driver sees the
 * same ACL gaps that the raw-input probe sees, they arise below the driver (controller,
 * air, the mouse); if the driver's ACL stream is regular, they arise above it (BthMini,
 * HID, raw input).  The poll-tick periods show whether the driver's own 2 ms poll stalled.
 *
 * Times are 100 ns units (KeQueryInterruptTime on Windows).  Counts only.
 *  ACL inter-arrival gaps (any ACL packet received from the controller), counted only
 *  inside an active stream: the previous inter-arrival was < 50 ms, and the gap is < 1 s
 *  (idle pauses are not gaps).  Buckets [<20) [20,50) [50,100) [100,200) [200,500)
 *  [500,1000) ms, and the largest counted gap.
 *  Poll ticks: periods > 10, > 50, > 100 ms, and the largest period.
 */
#ifndef BCMBT_TIMING_H
#define BCMBT_TIMING_H

#include "bcmbt_wire.h"

typedef struct bcmbt_timing {
    uint64_t acl_last, acl_prev_gap;   /* 100 ns; prev_gap 0 = none yet */
    uint32_t acl_packets, acl_backwards;
    uint32_t acl_gap[6];
    uint32_t acl_gap_max_us;
    uint64_t tick_last;
    uint32_t ticks;
    uint32_t tick_late[3];             /* > 10, > 50, > 100 ms */
    uint32_t tick_max_us;
} bcmbt_timing;

void bcmbt_timing_init(bcmbt_timing *t);
void bcmbt_timing_acl(bcmbt_timing *t, uint64_t now_100ns);
void bcmbt_timing_tick(bcmbt_timing *t, uint64_t now_100ns);

#define BCMBT_TIMING_WORDS 14u
uint32_t bcmbt_timing_word(const bcmbt_timing *t, unsigned i);
const char *bcmbt_timing_name(unsigned i);

#endif
