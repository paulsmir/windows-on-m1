/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_start.c, decision and points (the boot walk is test_start_walk.c).
 *  A. decision, exhaustive over mode {0,1,2} x proven x gates x arm x skip x reset x
 *     vmatch x same_boot x live x bad 0..K+1 x (seq, shut, exit) patterns:
 *     A1 no start and no write at all when the gates fail;
 *     A2 one-shot (mode != 1 or not proven): identical to 0.0.16.0 (start iff Arm = 1, Arm
 *        consumed exactly then, nothing else written);
 *     A3 no start in quarantine; a persistent start always writes StartLive = 1 and a new
 *        LiveSeq (B1: the live period begins before the first chip write);
 *     A4 one-shots consumed exactly when acted upon; a stale Arm is consumed by every
 *        persistent decision (cross-review B5);
 *     A5 a skip never changes BadBoots beyond the counting of StartLive;
 *     A6 ResetFailures or a version change are the only way out of quarantine;
 *     A7 a re-decision in the same boot never counts that boot's own StartLive;
 *     A8 PrevExit encodes (shut == seq, exit == seq, live) of the persisted state;
 *     A9 (cross-review B6) a persistent-mode input that is present but unreadable or of the
 *        wrong type is "unknown": no start and no write at all in persistent mode; one-shot
 *        mode is unaffected.
 *  B. points, from every state and every boot flag set, every point sequence up to length
 *     6: only EXIT/SHUTDOWN change the persisted state, EXIT/SHUTDOWN clear BadBoots only
 *     after READY without failure, a failed start is counted once, nothing happens without
 *     a persistent start. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_start.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define K BCMBT_START_MAX_BAD

static int st_eq(const bcmbt_start_state *a, const bcmbt_start_state *b)
{
    return a->live == b->live && a->bad == b->bad && a->seq == b->seq && a->shut == b->shut && a->exit == b->exit;
}

static void part_a(void)
{
    static const uint32_t seqs[][3] = {   /* seq, shut, exit */
        { 0, 0, 0 }, { 5, 5, 5 }, { 5, 5, 4 }, { 5, 4, 5 }, { 5, 4, 4 }, { 0xffffffffu, 0xffffffffu, 1 },
    };
    unsigned mode, proven, gates, arm, skip, reset, vmatch, same, live, bad, sq, unk;
    unsigned long n = 0, starts = 0;
    for (mode = 0; mode < 3; mode++)
    for (proven = 0; proven < 2; proven++)
    for (gates = 0; gates < 2; gates++)
    for (arm = 0; arm < 2; arm++)
    for (skip = 0; skip < 2; skip++)
    for (reset = 0; reset < 2; reset++)
    for (vmatch = 0; vmatch < 2; vmatch++)
    for (same = 0; same < 2; same++)
    for (live = 0; live < 2; live++)
    for (bad = 0; bad <= K + 1; bad++)
    for (sq = 0; sq < sizeof(seqs) / sizeof(seqs[0]); sq++)
    for (unk = 0; unk < 2; unk++) {
        bcmbt_start_in in;
        bcmbt_start_out o;
        int persistent = mode == 1 && proven, q_after;
        unsigned code;
        uint32_t bad2 = bad;
        memset(&in, 0, sizeof(in));
        in.mode = (uint8_t)mode; in.proven = (uint8_t)proven; in.gates = (uint8_t)gates;
        in.arm = (uint8_t)arm; in.skip = (uint8_t)skip; in.reset = (uint8_t)reset;
        in.vmatch = (uint8_t)vmatch; in.same_boot = (uint8_t)same; in.unreadable = (uint8_t)unk;
        in.st.live = (uint8_t)live; in.st.bad = bad;
        in.st.seq = seqs[sq][0]; in.st.shut = seqs[sq][1]; in.st.exit = seqs[sq][2];
        memset(&o, 0xa5, sizeof(o));
        bcmbt_start_decide(&in, &o);
        n++;
        starts += o.start;
        code = o.decision & 0xffu;
        CHECK(o.start == 0 || o.start == 1);
        CHECK(((o.decision & BCMBT_SD_F_UNPROVEN) != 0) == (mode == 1 && !proven));
        if (!gates) {                                                     /* A1 */
            CHECK(!o.start && code == BCMBT_SD_GATES);
            CHECK(!o.arm_w && !o.skip_w && !o.reset_w && !o.version_w && !o.state_w);
            CHECK((o.decision >> BCMBT_SD_PREV_SHIFT) == 0);
            continue;
        }
        if (!persistent) {                                                /* A2 */
            CHECK(o.start == arm && o.arm_w == arm);
            CHECK(code == (arm ? BCMBT_SD_START : BCMBT_SD_NOT_ARMED));
            CHECK(!o.skip_w && !o.reset_w && !o.version_w && !o.state_w);
            CHECK((o.decision & ~(uint32_t)(0xffu | BCMBT_SD_F_UNPROVEN)) == 0);
            continue;
        }
        CHECK(o.decision & BCMBT_SD_F_PERSISTENT);
        if (unk) {                                                        /* A9 */
            CHECK(!o.start && code == BCMBT_SD_UNREADABLE);
            CHECK(!o.arm_w && !o.skip_w && !o.reset_w && !o.version_w && !o.state_w);
            continue;
        }
        /* B5: a stale Arm is consumed by every persistent decision (it never started the
         * chip here, so it must not survive to start an unproven version later) */
        CHECK(o.arm_w == arm && ((o.decision & BCMBT_SD_F_STALE_ARM) != 0) == (arm != 0));
        CHECK(o.skip_w == skip && o.reset_w == reset);                    /* A4 */
        CHECK(o.version_w == !vmatch);
        if (live && !same)                                                /* A7 */
            bad2 = bad2 + 1;
        if (reset || !vmatch)
            bad2 = 0;
        q_after = bad2 >= K;
        CHECK(((o.decision & BCMBT_SD_F_QUARANTINED) != 0) == q_after);
        CHECK(o.st.bad == bad2);                                          /* A5 */
        CHECK(((o.decision & BCMBT_SD_F_UNCLEAN) != 0) == (live && !same));
        CHECK(((o.decision & BCMBT_SD_F_RESET) != 0) == (reset != 0));
        CHECK(((o.decision & BCMBT_SD_F_VERSION) != 0) == (vmatch == 0));
        {                                                                 /* A8 */
            uint32_t prev = o.decision >> BCMBT_SD_PREV_SHIFT;
            if (seqs[sq][0] == 0 || same)
                CHECK(prev == 0);
            else
                CHECK(prev == ((seqs[sq][1] == seqs[sq][0] ? 1u : 0u) | (seqs[sq][2] == seqs[sq][0] ? 2u : 0u) |
                               (live ? 4u : 0u)));
        }
        CHECK(o.st.shut == seqs[sq][1] && o.st.exit == seqs[sq][2]);
        if (skip) {
            CHECK(!o.start && code == BCMBT_SD_SKIPPED);
        } else if (q_after) {
            CHECK(!o.start && code == BCMBT_SD_QUARANTINE);               /* A3 */
        } else {
            CHECK(o.start && code == BCMBT_SD_START && o.state_w);        /* A3 */
            CHECK(o.st.live == 1 && o.st.seq != 0 && o.st.seq != seqs[sq][0] && o.st.bad < K);
        }
        if (!o.start)
            CHECK(o.st.live == (live && same) && o.st.seq == seqs[sq][0]);
        if (bad >= K && !reset && vmatch)                                 /* A6 */
            CHECK(!o.start);
        if ((reset || !vmatch) && !skip)
            CHECK(o.start);
        {
            bcmbt_start_state in_st = in.st;
            CHECK(o.state_w == (o.start || !st_eq(&o.st, &in_st)));
        }
    }
    printf("bcmbt_start: decision exhaustive over %lu inputs (%lu starts)\n", n, starts);
}

static unsigned long walks;

static void walk(bcmbt_start_state s, bcmbt_start_boot b, int cas, unsigned depth)
{
    unsigned pt;
    walks++;
    if (depth == 0)
        return;
    for (pt = 0; pt < BCMBT_PT_COUNT; pt++) {
        bcmbt_start_state t = s;
        bcmbt_start_boot c = b;
        int ch = bcmbt_start_point(&t, &c, (bcmbt_start_pt)pt, cas);
        CHECK(ch == !st_eq(&s, &t));
        if (!b.started) {
            CHECK(!ch && memcmp(&c, &b, sizeof(b)) == 0);
            continue;
        }
        CHECK(t.seq == s.seq);
        if (pt == BCMBT_PT_READY || pt == BCMBT_PT_CLEAN_FAIL) {
            CHECK(!ch);
            CHECK(pt == BCMBT_PT_READY ? c.ready : c.failed);
        } else if (!s.live) {
            CHECK(!ch);   /* EXIT/SHUTDOWN after the live period ended: nothing */
        } else if (pt == BCMBT_PT_SHUTDOWN && !cas) {
            CHECK(t.shut == s.seq && t.live == 1 && t.bad == s.bad && t.exit == s.exit);
        } else {          /* the orderly clear */
            CHECK(t.live == 0 && t.exit == s.seq);
            CHECK(pt == BCMBT_PT_EXIT ? t.shut == s.shut : t.shut == s.seq);
            if (b.ready && !b.failed)
                CHECK(t.bad == 0);
            else
                CHECK(t.bad == (b.counted ? s.bad : s.bad + 1) && c.counted);
        }
        walk(t, c, cas, depth - 1);
    }
}

static void part_b(void)
{
    unsigned live, bad, f, cas;
    for (cas = 0; cas < 2; cas++)
    for (live = 0; live < 2; live++)
    for (bad = 0; bad <= K + 1; bad++)
    for (f = 0; f < 16; f++) {
        bcmbt_start_state s;
        bcmbt_start_boot b;
        memset(&s, 0, sizeof(s));
        s.live = (uint8_t)live; s.bad = bad; s.seq = 7; s.shut = 6; s.exit = 6;
        b.started = (uint8_t)(f & 1); b.ready = (uint8_t)((f >> 1) & 1);
        b.failed = (uint8_t)((f >> 2) & 1); b.counted = (uint8_t)((f >> 3) & 1);
        walk(s, b, (int)cas, 6);
    }
    {
        bcmbt_start_state s;
        bcmbt_start_boot b;
        memset(&s, 0, sizeof(s));
        bcmbt_start_began(&b);
        CHECK(b.started && !b.ready && !b.failed && !b.counted);
        CHECK(bcmbt_start_point(NULL, &b, BCMBT_PT_EXIT, 0) == 0);
        CHECK(bcmbt_start_point(&s, NULL, BCMBT_PT_EXIT, 0) == 0);
        CHECK(bcmbt_start_point(&s, &b, BCMBT_PT_COUNT, 0) == 0);
    }
    printf("bcmbt_start: point walk %lu sequences (depth 6 from every state)\n", walks);
}

int main(void)
{
    part_a();
    part_b();
    printf("bcmbt_start: all tests passed\n");
    return 0;
}
