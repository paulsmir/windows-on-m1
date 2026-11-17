/* SPDX-License-Identifier: MIT */
/* See bcmbt_start.h. */
#include "bcmbt_start.h"

#include <string.h>

static uint32_t sat_inc(uint32_t v)
{
    return v != 0xffffffffu ? v + 1u : v;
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
    if (!persistent) {                          /* one-shot: the pre-0.0.17.0 rule */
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
    /* count what the previous start left behind, then forgive on request / new version */
    if (in->st.pend) {
        out->st.fs = sat_inc(out->st.fs);
        out->st.pend = 0;
        out->decision |= BCMBT_SD_F_PEND;
    }
    if (in->st.uncl) {
        out->st.ue = sat_inc(out->st.ue);
        out->st.uncl = 0;
        out->decision |= BCMBT_SD_F_UNCLEAN;
    }
    if (in->reset) {
        out->st.fs = out->st.ue = 0;
        out->reset_w = 1;
        out->decision |= BCMBT_SD_F_RESET;
    }
    if (!in->vmatch) {
        out->st.fs = out->st.ue = 0;
        out->version_w = 1;
        out->decision |= BCMBT_SD_F_VERSION;
    }
    quarantined = out->st.fs >= BCMBT_START_MAX_FAILED || out->st.ue >= BCMBT_START_MAX_UNCLEAN;
    if (quarantined)
        out->decision |= BCMBT_SD_F_QUARANTINED;
    if (in->skip) {
        out->skip_w = 1;
        out->decision |= BCMBT_SD_SKIPPED;
    } else if (quarantined) {
        out->decision |= BCMBT_SD_QUARANTINE;
    } else {
        out->start = 1;
        out->st.pend = 1;   /* written and flushed before the first chip write */
        out->decision |= BCMBT_SD_START;
    }
    /* a persistent start always writes (and flushes) StartPending, even when unchanged:
     * the write and read-back prove the hive is writable before the first chip write */
    out->state_w = out->start || out->st.pend != in->st.pend || out->st.uncl != in->st.uncl ||
                   out->st.fs != in->st.fs || out->st.ue != in->st.ue;
}

int bcmbt_start_event(bcmbt_start_state *st, bcmbt_start_ev ev)
{
    bcmbt_start_state o;
    if (!st)
        return 0;
    o = *st;
    switch (ev) {
    case BCMBT_EV_READY:
        st->pend = 0;
        st->fs = 0;
        break;
    case BCMBT_EV_CLEAN_FAIL:
        if (st->pend) {
            st->pend = 0;
            st->fs = sat_inc(st->fs);
        }
        break;
    case BCMBT_EV_RUNNING:
    case BCMBT_EV_RESUME:
        st->uncl = 1;
        break;
    case BCMBT_EV_D0EXIT:
        st->uncl = 0;
        st->ue = 0;
        break;
    default:
        return 0;
    }
    return o.pend != st->pend || o.uncl != st->uncl || o.fs != st->fs || o.ue != st->ue;
}
