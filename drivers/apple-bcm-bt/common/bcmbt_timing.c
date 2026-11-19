/* SPDX-License-Identifier: MIT */
/* See bcmbt_timing.h. */
#include "bcmbt_timing.h"

#include <string.h>

#define U_MS 10000u   /* 100 ns units per ms */

static void inc(uint32_t *c)
{
    if (*c != 0xffffffffu)
        (*c)++;
}

static uint32_t to_us(uint64_t d)
{
    uint64_t us = d / 10u;
    return us > 0xffffffffu ? 0xffffffffu : (uint32_t)us;
}

void bcmbt_timing_init(bcmbt_timing *t)
{
    memset(t, 0, sizeof(*t));
}

void bcmbt_timing_acl(bcmbt_timing *t, uint64_t now)
{
    uint64_t gap;
    inc(&t->acl_packets);
    if (t->acl_packets == 1) {
        t->acl_last = now;
        return;
    }
    if (now < t->acl_last) {
        inc(&t->acl_backwards);
        return;
    }
    gap = now - t->acl_last;
    t->acl_last = now;
    if (t->acl_prev_gap != 0 && t->acl_prev_gap < 50u * U_MS && gap < 1000u * U_MS) {
        unsigned b = gap < 20u * U_MS ? 0u : gap < 50u * U_MS ? 1u : gap < 100u * U_MS ? 2u :
                     gap < 200u * U_MS ? 3u : gap < 500u * U_MS ? 4u : 5u;
        inc(&t->acl_gap[b]);
        if (to_us(gap) > t->acl_gap_max_us)
            t->acl_gap_max_us = to_us(gap);
    }
    t->acl_prev_gap = gap != 0 ? gap : 1u;   /* two packets in one poll: an active stream */
}

void bcmbt_timing_tick(bcmbt_timing *t, uint64_t now)
{
    uint64_t d;
    inc(&t->ticks);
    if (t->ticks == 1 || now < t->tick_last) {
        t->tick_last = now;
        return;
    }
    d = now - t->tick_last;
    t->tick_last = now;
    if (d > 10u * U_MS)
        inc(&t->tick_late[0]);
    if (d > 50u * U_MS)
        inc(&t->tick_late[1]);
    if (d > 100u * U_MS)
        inc(&t->tick_late[2]);
    if (to_us(d) > t->tick_max_us)
        t->tick_max_us = to_us(d);
}

static const char *const names[BCMBT_TIMING_WORDS] = {
    "AclGapLt20", "AclGap20", "AclGap50", "AclGap100", "AclGap200", "AclGap500", "AclGapMaxUs",
    "AclTimedPkts", "AclClockBack", "PollTicksTimed", "PollLate10", "PollLate50", "PollLate100",
    "PollMaxUs",
};

const char *bcmbt_timing_name(unsigned i)
{
    return i < BCMBT_TIMING_WORDS ? names[i] : NULL;
}

uint32_t bcmbt_timing_word(const bcmbt_timing *t, unsigned i)
{
    if (!t || i >= BCMBT_TIMING_WORDS)
        return 0;
    if (i < 6)
        return t->acl_gap[i];
    switch (i) {
    case 6: return t->acl_gap_max_us;
    case 7: return t->acl_packets;
    case 8: return t->acl_backwards;
    case 9: return t->ticks;
    case 10: return t->tick_late[0];
    case 11: return t->tick_late[1];
    case 12: return t->tick_late[2];
    default: return t->tick_max_us;
    }
}
