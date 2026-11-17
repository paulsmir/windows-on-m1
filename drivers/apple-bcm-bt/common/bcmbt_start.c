/* SPDX-License-Identifier: MIT */
/* See bcmbt_start.h. */
#include "bcmbt_start.h"

#include <string.h>

static uint32_t sat_inc(uint32_t v)
{
    return v != 0xffffffffu ? v + 1u : v;
}

/* field by field: the struct has padding, memcmp would compare it */
static int st_eq(const bcmbt_start_state *a, const bcmbt_start_state *b)
{
    return a->live == b->live && a->bad == b->bad && a->seq == b->seq && a->shut == b->shut &&
           a->exit == b->exit;
}

static uint32_t next_seq(uint32_t v)
{
    return v + 1u != 0 ? v + 1u : 1u;   /* 0 = never used */
}

void bcmbt_start_decide(const bcmbt_start_in *in, bcmbt_start_out *out)
{
    int persistent, quarantined;
    memset(out, 0, sizeof(*out));
    out->st = in->st;
    persistent = in->mode == 1 && in->proven;
    if (in->mode == 1 && !in->proven)
        out->decision |= BCMBT_SD_F_UNPROVEN;   /* R1: an unproven version never starts by itself */
    if (!in->gates) {                           /* nothing read, counted or consumed */
        out->decision |= BCMBT_SD_GATES;
        return;
    }
    if (!persistent) {                          /* one-shot: the 0.0.16.0 rule */
        if (in->arm) {
            out->start = 1;
            out->arm_w = 1;
            out->decision |= BCMBT_SD_START;
        } else {
            out->decision |= BCMBT_SD_NOT_ARMED;
        }
        return;
    }
    out->decision |= BCMBT_SD_F_PERSISTENT;
    if (in->unreadable) {    /* B6: unknown is never 0 - no start, touch nothing */
        out->decision |= BCMBT_SD_UNREADABLE;
        return;
    }
    if (in->arm) {   /* B5: a stale one-shot Arm never survives a persistent decision */
        out->arm_w = 1;
        out->decision |= BCMBT_SD_F_STALE_ARM;
    }
    if (in->st.seq != 0 && !in->same_boot) {   /* PrevExit: how the last live period ended, as persisted */
        uint32_t prev = (in->st.shut == in->st.seq ? 1u : 0u) | (in->st.exit == in->st.seq ? 2u : 0u) |
                        (in->st.live ? 4u : 0u);
        out->decision |= prev << BCMBT_SD_PREV_SHIFT;
    }
    /* count the boot that left StartLive set, then forgive on request / new version */
    if (in->st.live && !in->same_boot) {
        out->st.bad = sat_inc(out->st.bad);
        out->st.live = 0;
        out->decision |= BCMBT_SD_F_UNCLEAN;
    }
    if (in->reset) {
        out->st.bad = 0;
        out->reset_w = 1;
        out->decision |= BCMBT_SD_F_RESET;
    }
    if (!in->vmatch) {
        out->st.bad = 0;
        out->version_w = 1;
        out->decision |= BCMBT_SD_F_VERSION;
    }
    quarantined = out->st.bad >= BCMBT_START_MAX_BAD;
    if (quarantined)
        out->decision |= BCMBT_SD_F_QUARANTINED;
    if (in->skip) {
        out->skip_w = 1;
        out->decision |= BCMBT_SD_SKIPPED;
    } else if (quarantined) {
        out->decision |= BCMBT_SD_QUARANTINE;
    } else {
        /* B1: the live period begins with the decision, flushed before the first chip
         * write; only an orderly exit ends it */
        out->start = 1;
        out->st.live = 1;
        out->st.seq = next_seq(in->st.seq);
        out->decision |= BCMBT_SD_START;
    }
    out->state_w = out->start || !st_eq(&out->st, &in->st);
}

void bcmbt_start_began(bcmbt_start_boot *b)
{
    memset(b, 0, sizeof(*b));
    b->started = 1;
}

/* the orderly end of a live period */
static void orderly(bcmbt_start_state *st, bcmbt_start_boot *b)
{
    st->live = 0;
    st->exit = st->seq;
    if (b->ready && !b->failed) {
        st->bad = 0;
    } else if (!b->counted) {   /* a start that failed cleanly is a bad boot, counted once */
        st->bad = sat_inc(st->bad);
        b->counted = 1;
    }
}

int bcmbt_start_point(bcmbt_start_state *st, bcmbt_start_boot *b, bcmbt_start_pt pt, int clear_at_shutdown)
{
    bcmbt_start_state o;
    if (!st || !b || !b->started)
        return 0;
    o = *st;
    switch (pt) {
    case BCMBT_PT_READY:
        b->ready = 1;
        break;
    case BCMBT_PT_CLEAN_FAIL:
        b->failed = 1;
        break;
    case BCMBT_PT_EXIT:
        if (st->live)
            orderly(st, b);
        break;
    case BCMBT_PT_SHUTDOWN:   /* B4 measurement, and the clear itself when configured */
        if (st->live) {
            st->shut = st->seq;
            if (clear_at_shutdown)
                orderly(st, b);
        }
        break;
    default:
        return 0;
    }
    return !st_eq(&o, st);
}
