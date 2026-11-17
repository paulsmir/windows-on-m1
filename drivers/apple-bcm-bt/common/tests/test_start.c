/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_start.c (persistent start, architect review R1-R3).
 *  A. decision, exhaustive over mode {0,1,2} x proven x gates x arm x skip x reset x
 *     vmatch x pend x uncl x fs 0..N+1 x ue 0..M+1:
 *     A1 no start and no write at all when the gates fail;
 *     A2 one-shot (mode != 1 or not proven): identical to the pre-0.0.17.0 rule (start iff
 *        Arm = 1, Arm consumed exactly then, nothing else written);
 *     A3 no start in quarantine; a start always sets StartPending with counters below
 *        the limits;
 *     A4 one-shots consumed exactly when acted upon (Skip/Reset only in persistent mode
 *        with the gates passing, Arm only in one-shot mode on a start);
 *     A5 a skip is never counted and never changes the counters;
 *     A6 ResetFailures or a version change are the only way out of quarantine;
 *     A7 the decision code and flags agree with the outputs.
 *  B. lifecycle events, exhaustive over every state and every event sequence up to
 *     length 6 (D0Exit never running between two events is one of the sequences).
 *  C. boot sequences (outcome per boot, exhaustive up to 8 boots): at most N consecutive
 *     starts that left StartPending, at most M consecutive unclean boots, quarantine is
 *     absorbing without a reset or a version change, and one healthy start clears it all. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_start.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define N BCMBT_START_MAX_FAILED
#define M BCMBT_START_MAX_UNCLEAN

static void part_a(void)
{
    unsigned mode, proven, gates, arm, skip, reset, vmatch, pend, uncl, fs, ue;
    unsigned long n = 0, starts = 0;
    for (mode = 0; mode < 3; mode++)
    for (proven = 0; proven < 2; proven++)
    for (gates = 0; gates < 2; gates++)
    for (arm = 0; arm < 2; arm++)
    for (skip = 0; skip < 2; skip++)
    for (reset = 0; reset < 2; reset++)
    for (vmatch = 0; vmatch < 2; vmatch++)
    for (pend = 0; pend < 2; pend++)
    for (uncl = 0; uncl < 2; uncl++)
    for (fs = 0; fs <= N + 1; fs++)
    for (ue = 0; ue <= M + 1; ue++) {
        bcmbt_start_in in;
        bcmbt_start_out o;
        int persistent = mode == 1 && proven, q_after;
        unsigned code;
        uint32_t fs2 = fs, ue2 = ue;
        memset(&in, 0, sizeof(in));
        in.mode = (uint8_t)mode; in.proven = (uint8_t)proven; in.gates = (uint8_t)gates;
        in.arm = (uint8_t)arm; in.skip = (uint8_t)skip; in.reset = (uint8_t)reset;
        in.vmatch = (uint8_t)vmatch;
        in.st.pend = (uint8_t)pend; in.st.uncl = (uint8_t)uncl; in.st.fs = fs; in.st.ue = ue;
        memset(&o, 0xa5, sizeof(o));
        bcmbt_start_decide(&in, &o);
        n++;
        starts += o.start;
        code = o.decision & 0xffu;
        CHECK(o.start == 0 || o.start == 1);
        CHECK(((o.decision & BCMBT_SD_F_UNPROVEN) != 0) == (mode == 1 && !proven));
        /* A1 */
        if (!gates) {
            CHECK(!o.start && code == BCMBT_SD_GATES);
            CHECK(!o.arm_w && !o.skip_w && !o.reset_w && !o.version_w && !o.state_w);
            continue;
        }
        /* A2 */
        if (!persistent) {
            CHECK(o.start == arm && o.arm_w == arm);
            CHECK(code == (arm ? BCMBT_SD_START : BCMBT_SD_NOT_ARMED));
            CHECK(!o.skip_w && !o.reset_w && !o.version_w && !o.state_w);
            CHECK(!(o.decision & (BCMBT_SD_F_PERSISTENT | BCMBT_SD_F_RESET | BCMBT_SD_F_VERSION |
                                  BCMBT_SD_F_PEND | BCMBT_SD_F_UNCLEAN | BCMBT_SD_F_QUARANTINED)));
            continue;
        }
        CHECK(o.decision & BCMBT_SD_F_PERSISTENT);
        CHECK(!o.arm_w);                                   /* A4: Arm untouched in mode 1 */
        CHECK(o.skip_w == skip && o.reset_w == reset);     /* A4 */
        CHECK(o.version_w == !vmatch);
        /* the reference: count, then reset */
        if (pend) fs2++;
        if (uncl) ue2++;
        if (reset || !vmatch) fs2 = ue2 = 0;
        q_after = fs2 >= N || ue2 >= M;
        CHECK(((o.decision & BCMBT_SD_F_QUARANTINED) != 0) == q_after);
        CHECK(o.st.fs == fs2 && o.st.ue == ue2 && o.st.uncl == 0);   /* A5: skip not counted */
        CHECK(((o.decision & BCMBT_SD_F_PEND) != 0) == (pend != 0));
        CHECK(((o.decision & BCMBT_SD_F_UNCLEAN) != 0) == (uncl != 0));
        CHECK(((o.decision & BCMBT_SD_F_RESET) != 0) == (reset != 0));
        CHECK(((o.decision & BCMBT_SD_F_VERSION) != 0) == (vmatch == 0));
        if (skip) {
            CHECK(!o.start && code == BCMBT_SD_SKIPPED && o.st.pend == 0);
        } else if (q_after) {
            CHECK(!o.start && code == BCMBT_SD_QUARANTINE && o.st.pend == 0);   /* A3 */
        } else {
            CHECK(o.start && code == BCMBT_SD_START && o.st.pend == 1 && o.state_w);  /* A3 */
            CHECK(o.st.fs < N && o.st.ue < M);
        }
        /* A6: from quarantine without reset/version: never a start */
        if ((fs >= N || ue >= M) && !reset && vmatch)
            CHECK(!o.start);
        if ((reset || !vmatch) && !skip)
            CHECK(o.start);
        /* state written whenever it differs, and on every persistent start */
        CHECK(o.state_w == (o.start || o.st.pend != pend || o.st.uncl != uncl || o.st.fs != fs || o.st.ue != ue));
    }
    printf("bcmbt_start: decision exhaustive over %lu inputs (%lu starts)\n", n, starts);
}

static bcmbt_start_state ref_event(bcmbt_start_state s, unsigned ev)
{
    switch (ev) {
    case BCMBT_EV_READY: s.pend = 0; s.fs = 0; break;
    case BCMBT_EV_CLEAN_FAIL: if (s.pend) { s.pend = 0; s.fs++; } break;
    case BCMBT_EV_RUNNING: case BCMBT_EV_RESUME: s.uncl = 1; break;
    case BCMBT_EV_D0EXIT: s.uncl = 0; s.ue = 0; break;
    default: break;
    }
    return s;
}

static unsigned long walks;
static void walk(bcmbt_start_state s, unsigned depth)
{
    unsigned ev;
    walks++;
    if (depth == 0)
        return;
    for (ev = 0; ev < BCMBT_EV_COUNT; ev++) {
        bcmbt_start_state t = s, r = ref_event(s, ev);
        int ch = bcmbt_start_event(&t, (bcmbt_start_ev)ev);
        CHECK(t.pend == r.pend && t.uncl == r.uncl && t.fs == r.fs && t.ue == r.ue);
        CHECK(ch == (memcmp(&s, &t, sizeof(s)) != 0));
        CHECK(t.uncl <= s.uncl || ev == BCMBT_EV_RUNNING || ev == BCMBT_EV_RESUME);
        CHECK(t.fs >= s.fs || ev == BCMBT_EV_READY);
        CHECK(t.ue >= s.ue || ev == BCMBT_EV_D0EXIT);
        CHECK(t.pend <= s.pend);   /* only a START decision sets it */
        walk(t, depth - 1);
    }
}

static void part_b(void)
{
    unsigned pend, uncl, fs, ue;
    for (pend = 0; pend < 2; pend++)
    for (uncl = 0; uncl < 2; uncl++)
    for (fs = 0; fs <= N + 1; fs++)
    for (ue = 0; ue <= M + 1; ue++) {
        bcmbt_start_state s;
        memset(&s, 0, sizeof(s));
        s.pend = (uint8_t)pend; s.uncl = (uint8_t)uncl; s.fs = fs; s.ue = ue;
        walk(s, 6);
    }
    CHECK(bcmbt_start_event(NULL, BCMBT_EV_READY) == 0);
    {
        bcmbt_start_state s = { 1, 1, 1, 1 };
        CHECK(bcmbt_start_event(&s, BCMBT_EV_COUNT) == 0 && s.pend == 1);
    }
    printf("bcmbt_start: lifecycle walk %lu sequences (depth 6 from every state)\n", walks);
}

/* C: per boot, after a START: 0 hang in setup (no event), 1 clean fail, 2 ready + running,
 * then power loss (no D0Exit), 3 ready + running + orderly D0Exit, 4 ready + running +
 * D0Exit + resume, then power loss. */
enum { OUTCOMES = 5, BOOTS = 8 };
static unsigned long seqs;
static void boots(bcmbt_start_state s, unsigned left, unsigned hang_run, unsigned uncl_run, int quarantined)
{
    unsigned k;
    bcmbt_start_in in;
    bcmbt_start_out o;
    seqs++;
    if (left == 0)
        return;
    memset(&in, 0, sizeof(in));
    in.mode = 1; in.proven = 1; in.gates = 1; in.vmatch = 1;
    in.st = s;
    bcmbt_start_decide(&in, &o);
    if (quarantined)
        CHECK(!o.start);          /* absorbing without reset / version change */
    if (!o.start) {
        CHECK((o.decision & 0xffu) == BCMBT_SD_QUARANTINE);
        /* leaving it: a reset starts again with counters 0 */
        in.reset = 1;
        {
            bcmbt_start_out r;
            bcmbt_start_decide(&in, &r);
            CHECK(r.start && r.st.fs == 0 && r.st.ue == 0);
        }
        boots(o.st, left - 1, hang_run, uncl_run, 1);
        return;
    }
    for (k = 0; k < OUTCOMES; k++) {
        bcmbt_start_state t = o.st;
        unsigned hr = 0, ur = 0;
        switch (k) {
        case 0: hr = hang_run + 1; ur = uncl_run; break;   /* a hang does not clear UncleanExits */
        case 1: (void)bcmbt_start_event(&t, BCMBT_EV_CLEAN_FAIL); hr = hang_run + 1; ur = uncl_run; break;
        case 2: (void)bcmbt_start_event(&t, BCMBT_EV_READY); (void)bcmbt_start_event(&t, BCMBT_EV_RUNNING);
                ur = uncl_run + 1; break;
        case 3: (void)bcmbt_start_event(&t, BCMBT_EV_READY); (void)bcmbt_start_event(&t, BCMBT_EV_RUNNING);
                (void)bcmbt_start_event(&t, BCMBT_EV_D0EXIT); break;
        default: (void)bcmbt_start_event(&t, BCMBT_EV_READY); (void)bcmbt_start_event(&t, BCMBT_EV_RUNNING);
                (void)bcmbt_start_event(&t, BCMBT_EV_D0EXIT); (void)bcmbt_start_event(&t, BCMBT_EV_RESUME);
                ur = 1; break;   /* the orderly D0Exit ended the previous run */
        }
        CHECK(hr <= N && ur <= M);   /* never more consecutive bad starts than the limits */
        if (k == 3)
            CHECK(t.fs == 0 && t.ue == 0 && !t.pend && !t.uncl);   /* one healthy start clears */
        boots(t, left - 1, hr, ur, 0);
    }
}

int main(void)
{
    bcmbt_start_state s0;
    part_a();
    part_b();
    memset(&s0, 0, sizeof(s0));
    boots(s0, BOOTS, 0, 0, 0);
    printf("bcmbt_start: %lu boot sequences (up to %u boots, %u outcomes); all tests passed\n",
           seqs, (unsigned)BOOTS, (unsigned)OUTCOMES);
    return 0;
}
