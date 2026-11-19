/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_timing.c (next package, the 89-145 ms gap question of EXP2738):
 *  T1 ACL inter-arrival gaps are bucketed only inside an active stream (previous gap
 *     < 50 ms) and below 1 s; the first packet and idle pauses are not gaps;
 *  T2 bucket edges 20 / 50 / 100 / 200 / 500 ms are exact, the maximum is kept;
 *  T3 poll-tick periods: late ticks counted at > 10, > 50, > 100 ms with the maximum;
 *  T4 times are 100 ns units (KeQueryInterruptTime); a clock that goes backwards is ignored;
 *  T5 receipt words and names: fixed count, unique short names. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_timing.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)
#define MS(x) ((uint64_t)(x) * 10000u)

int main(void)
{
    bcmbt_timing t;
    uint64_t now = MS(1000);
    unsigned i, j;

    bcmbt_timing_init(&t);
    /* T1/T2: a stream at 12 ms, then gaps of 19, 20, 49, 50, 99, 100, 199, 200, 499, 500,
     * 999 ms each followed by a return to 12 ms; then an idle pause of 3 s */
    bcmbt_timing_acl(&t, now);                       /* first packet: no gap */
    CHECK(t.acl_gap[0] == 0 && t.acl_gap_max_us == 0);
    {
        static const unsigned g[] = { 19, 20, 49, 50, 99, 100, 199, 200, 499, 500, 999 };
        for (i = 0; i < sizeof(g) / sizeof(g[0]); i++) {
            now += MS(12);
            bcmbt_timing_acl(&t, now);               /* active: previous gap 12 ms */
            now += MS(g[i]);
            bcmbt_timing_acl(&t, now);
        }
    }
    /* buckets: [<20) [20,50) [50,100) [100,200) [200,500) [500,1000); a gap counts only
     * when the previous inter-arrival was < 50 ms: the 12 ms gaps after 12/19/20/49 count,
     * the first one (no previous) and those after a gap >= 50 ms do not */
    CHECK(t.acl_gap[0] == 4);        /* the 19 and three 12 ms gaps */
    CHECK(t.acl_gap[1] == 2);        /* 20, 49 */
    CHECK(t.acl_gap[2] == 2);        /* 50, 99 */
    CHECK(t.acl_gap[3] == 2);        /* 100, 199 */
    CHECK(t.acl_gap[4] == 2);        /* 200, 499 */
    CHECK(t.acl_gap[5] == 2);        /* 500, 999 */
    CHECK(t.acl_gap_max_us == 999000u);
    {   /* the 12 ms that follows a long gap is not counted: the stream was not active */
        bcmbt_timing u;
        bcmbt_timing_init(&u);
        bcmbt_timing_acl(&u, MS(0));
        bcmbt_timing_acl(&u, MS(10));    /* 10: active from here */
        bcmbt_timing_acl(&u, MS(140));   /* 130 ms gap: counted (previous 10 < 50) */
        bcmbt_timing_acl(&u, MS(152));   /* 12 ms after a 130 ms gap: not active -> not counted */
        bcmbt_timing_acl(&u, MS(164));   /* 12 ms, previous 12: counted */
        CHECK(u.acl_gap[0] == 1 && u.acl_gap[3] == 1 && u.acl_packets == 5);
        bcmbt_timing_acl(&u, MS(3164));  /* idle pause 3 s: not a gap */
        bcmbt_timing_acl(&u, MS(3176));  /* after the pause: not active */
        CHECK(u.acl_gap[0] == 1 && u.acl_gap[5] == 0 && u.acl_gap_max_us == 130000u);
        bcmbt_timing_acl(&u, MS(3000));  /* clock backwards: ignored, no gap */
        CHECK(u.acl_packets == 8 && u.acl_backwards == 1);
    }
    /* T3: ticks */
    {
        bcmbt_timing p;
        uint64_t k = MS(5);
        bcmbt_timing_init(&p);
        bcmbt_timing_tick(&p, k);                 /* first tick: no period */
        for (i = 0; i < 100; i++) {
            k += MS(2);
            bcmbt_timing_tick(&p, k);
        }
        CHECK(p.ticks == 101 && p.tick_late[0] == 0 && p.tick_late[1] == 0 && p.tick_late[2] == 0);
        k += MS(11); bcmbt_timing_tick(&p, k);    /* > 10 */
        k += MS(51); bcmbt_timing_tick(&p, k);    /* > 10, > 50 */
        k += MS(150); bcmbt_timing_tick(&p, k);   /* > 10, > 50, > 100 */
        k += MS(10); bcmbt_timing_tick(&p, k);    /* exactly 10: not late */
        CHECK(p.tick_late[0] == 3 && p.tick_late[1] == 2 && p.tick_late[2] == 1);
        CHECK(p.tick_max_us == 150000u);
    }
    /* T5 */
    for (i = 0; i < BCMBT_TIMING_WORDS; i++) {
        const char *a = bcmbt_timing_name(i);
        CHECK(a && a[0] && strlen(a) <= 20);
        for (j = 0; j < i; j++)
            CHECK(strcmp(a, bcmbt_timing_name(j)) != 0);
    }
    CHECK(bcmbt_timing_name(BCMBT_TIMING_WORDS) == NULL && bcmbt_timing_word(&t, BCMBT_TIMING_WORDS) == 0);
    CHECK(bcmbt_timing_word(&t, 3) == t.acl_gap[3]);
    printf("bcmbt_timing: all tests passed\n");
    return 0;
}
