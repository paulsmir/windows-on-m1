/* SPDX-License-Identifier: MIT */
/* Boot walk of the persistent start (cross-review B1-B4).  Exhaustive over every sequence
 * of boot outcomes up to WALK_DEPTH boots, for ClearAtShutdown 0 and 1, through the glue
 * (start_glue.h) that performs the driver's calls in the driver's order.
 *
 * Boot outcomes (after a decision that started the chip; "crash" = the boot ends without
 * any further code: bugcheck, hang, power loss, forced reset):
 *   o1  crash after the decision flush, before the first chip write
 *   o2  crash during the firmware load / setup
 *   o3  clean failure, then orderly shutdown (notification + D0Exit)
 *   o4  clean failure, then crash
 *   o5  READY, crash (B1 window: before RUNNING)
 *   o6  READY, RUNNING, crash
 *   o7  READY, RUNNING, orderly shutdown
 *   o8  READY, RUNNING, shutdown notification, D0Exit whose write is lost (B4, environment)
 *   o9  READY, RUNNING, shutdown notification, crash before D0Exit's clear (with
 *       ClearAtShutdown the notification has already stopped the chip and cleared:
 *       that boot ended orderly)
 *   o10 READY, RUNNING, orderly shutdown, crash after D0Exit's clear
 *   o11 READY, RUNNING, sleep (D0Exit), resume with the firmware alive, crash
 *   o12 READY, RUNNING, sleep, resume with a chip re-boot (new decision), READY, crash (B2)
 *   o13 READY, RUNNING, sleep, resume with a chip re-boot, READY, orderly shutdown
 *   o14 READY, RUNNING, shutdown notification, D0Exit hangs while stopping the chip (N1;
 *       with ClearAtShutdown the notification stopped the chip already: orderly)
 * Orderly outcomes run D0Exit as its two driver steps: the chip stop, then the exit write.
 * A boot whose decision did not start the chip writes nothing to the chip.
 *
 * INVARIANT I1 (the safety property): the number of consecutive chip-writing boots that did
 * not end in an orderly exit never exceeds K (o2 o4 o5 o6 o9 o11 o12 are such boots; o1
 * writes no chip and does not break a run; o3 o7 o8 o10 o13 end orderly and do).
 * I2 (no false quarantine): sequences of orderly healthy boots (o7 o10 o13, and o8 when
 * ClearAtShutdown is set) always start.
 * I3 (B4 receipt): the next decision's PrevExit names how the previous boot ended
 * (3 orderly, 4 no exit, 5 shutdown persisted but the exit clear not).
 * WALK_K (environment) overrides K for the check (the RED run uses 0.0.17.0's own M = 3);
 * WALK_SEQ="6,2,6,2,6" walks that single sequence of outcomes (o-numbers) instead;
 * WALK_NO_I3=1 checks the safety property alone (used by the RED script).
 * WALK_EARLY=1 (c2): every boot may also be one whose shutdown notification arrives before
 * the start decision, and the system then shuts down with the D0Exit write lost (B4, as
 * measured on this platform).  Such a boot is orderly and healthy: I2 must keep holding
 * (no quarantine from shutdowns during PnP start).  Depth is limited (WALK_DEPTH). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "start_glue.h"

#define CHECK(x, why) do { if (!(x)) fail(why); } while (0)

enum { NOUT = 14 };
static const int ref_bad[NOUT] = { -1, 1, 0, 1, 1, 1, 0, 0, 1, 0, 1, 1, 0, 1 };
static int bad_of(unsigned o, int clear_at_shutdown)
{
    return (o == 8 || o == 13) && clear_at_shutdown ? 0 : ref_bad[o];
}

static void d0exit(void)   /* the driver's D0Exit: stop the chip, then the exit write */
{
    g_point(G_D0EXIT_STOP);
    g_point(G_D0EXIT);
}
static unsigned K = 2, depth_max = 7;
static int cas;
static unsigned seq[16], nseq;
static unsigned long boots_walked, starts_seen;
static unsigned forced[16], nforced;   /* WALK_SEQ */
static int check_i3 = 1;                /* WALK_NO_I3=1: the safety property alone */
static int early_mode;                  /* WALK_EARLY=1 */

static void fail(const char *why)
{
    unsigned i;
    fprintf(stderr, "FAIL [%s, ClearAtShutdown %d] %s; boot outcomes:", g_name(), cas, why);
    for (i = 0; i < nseq; i++)
        fprintf(stderr, " o%u", seq[i] + 1);
    fprintf(stderr, "\n");
    exit(1);
}

/* run one outcome on a started boot; returns the expected PrevExit for the next boot */
static unsigned run(unsigned o)
{
    switch (o) {
    case 0: case 1: return 4;
    case 2: g_point(G_CLEAN_FAIL); g_point(G_SHUTDOWN); d0exit(); return 3;
    case 3: g_point(G_CLEAN_FAIL); return 4;
    case 4: g_point(G_READY); return 4;
    case 5: g_point(G_READY); g_point(G_RUNNING); return 4;
    case 6: g_point(G_READY); g_point(G_RUNNING); g_point(G_SHUTDOWN); d0exit(); return 3;
    case 7:
        g_point(G_READY); g_point(G_RUNNING); g_point(G_SHUTDOWN);
        g_lose_writes(1); d0exit(); g_lose_writes(0);
        return cas ? 3 : 5;
    case 8: g_point(G_READY); g_point(G_RUNNING); g_point(G_SHUTDOWN); return cas ? 3 : 5;
    case 9: g_point(G_READY); g_point(G_RUNNING); g_point(G_SHUTDOWN); d0exit(); return 3;
    case 10: g_point(G_READY); g_point(G_RUNNING); g_point(G_SLEEP); g_point(G_RESUME_ALIVE); return 4;
    case 11:
        g_point(G_READY); g_point(G_RUNNING); g_point(G_SLEEP);
        if (g_redecide())
            g_point(G_READY);
        return 4;
    case 12:
        g_point(G_READY); g_point(G_RUNNING); g_point(G_SLEEP);
        if (g_redecide())
            g_point(G_READY);
        g_point(G_SHUTDOWN); d0exit();
        return 3;
    default:   /* 13 */
        g_point(G_READY); g_point(G_RUNNING); g_point(G_SHUTDOWN); g_point(G_D0EXIT_STOP);
        return cas ? 3 : 5;
    }
}

static int healthy(unsigned o)
{
    return o == 6 || o == 9 || o == 12 || (o == 7 && cas);
}

static void walk(unsigned depth, unsigned run_bad, int all_healthy, unsigned want_prev);

/* c2: a boot whose notification precedes the decision; if it starts anyway, the shutdown
 * proceeds and D0Exit's write is lost (B4).  Orderly, healthy; then the walk continues. */
static void walk_early(unsigned depth, unsigned run_bad, int all_healthy)
{
    int started;
    boots_walked++;
    seq[nseq++] = 14;   /* printed as o15 */
    started = g_boot_shutdown();
    if (started) {
        g_point(G_D0EXIT_STOP);
        g_lose_writes(1);
        g_point(G_D0EXIT);
        g_lose_writes(0);
    }
    (void)run_bad;
    if (depth > 0)
        walk(depth - 1, 0, all_healthy, 0);   /* PrevExit after such a boot is not checked */
    nseq--;
}

static void walk(unsigned depth, unsigned run_bad, int all_healthy, unsigned want_prev)
{
    unsigned char *save;
    unsigned o;
    int started;
    boots_walked++;
    if (early_mode && depth > 0) {   /* the next boot may be an early-shutdown boot instead */
        unsigned char *s0 = malloc(g_size());
        if (!s0)
            exit(2);
        g_save(s0);
        walk_early(depth - 1, run_bad, all_healthy);
        g_load(s0);
        free(s0);
    }
    started = g_boot();
    if (check_i3 && want_prev != 0 && g_prev_exit() != 0xFFFFFFFFu)
        CHECK(g_prev_exit() == want_prev, "I3 PrevExit does not name the previous boot's end");
    if (all_healthy)
        CHECK(started, "I2 a healthy orderly history did not start");
    if (!started || depth == 0)
        return;   /* no chip write: nothing else can change (no reset in this walk) */
    starts_seen++;
    save = malloc(g_size());
    if (!save)
        exit(2);
    g_save(save);
    for (o = 0; o < NOUT; o++) {
        unsigned rb = run_bad, prev;
        if (nforced && (nseq >= nforced || o != forced[nseq]))
            continue;
        g_load(save);
        seq[nseq++] = o;
        if (bad_of(o, cas) == 1) {
            rb++;
            CHECK(rb <= K, "I1 more consecutive non-orderly chip-writing boots than K");
        } else if (bad_of(o, cas) == 0) {
            rb = 0;
        }
        prev = run(o);
        walk(depth - 1, rb, all_healthy && healthy(o), prev);
        nseq--;
    }
    free(save);
}

int main(void)
{
    const char *k = getenv("WALK_K"), *d = getenv("WALK_DEPTH");
    if (k)
        K = (unsigned)atoi(k);
    if (getenv("WALK_NO_I3"))
        check_i3 = 0;
    if (getenv("WALK_EARLY"))
        early_mode = 1;
    if (d)
        depth_max = (unsigned)atoi(d);
    if (getenv("WALK_SEQ")) {
        const char *q = getenv("WALK_SEQ");
        while (*q && nforced < 16) {
            unsigned v = (unsigned)atoi(q);
            if (v < 1 || v > NOUT)
                return 2;
            forced[nforced++] = v - 1;
            while (*q && *q != ',')
                q++;
            if (*q == ',')
                q++;
        }
        depth_max = nforced;
    }
    for (cas = 0; cas < 2; cas++) {
        g_init(cas);
        nseq = 0;
        walk(depth_max, 0, 1, 0);
    }
    printf("start walk [%s]: invariant K=%u holds over %lu boots (%lu chip starts), depth %u, "
           "ClearAtShutdown 0 and 1\n", g_name(), K, boots_walked, starts_seen, depth_max);
    return 0;
}
