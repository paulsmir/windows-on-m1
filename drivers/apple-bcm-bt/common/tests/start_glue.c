/* SPDX-License-Identifier: MIT */
/* start_glue.h over the current bcmbt_start: the order AppleBcmBt.c uses (decision before
 * the first chip write, READY / clean failure after the bring-up, a re-decision on a resume
 * that re-boots the chip, SHUTDOWN from IRP_MJ_SHUTDOWN, EXIT in a D0Exit that ends the boot
 * (removal/stop or system shutdown); sleep and resume write nothing). */
#include <string.h>

#include "../bcmbt_start.h"
#include "start_glue.h"

static struct {
    bcmbt_start_state disk, mem;
    uint8_t disk_ver, mem_ver;
    bcmbt_start_boot boot;
    int lose, cas;
    int shutdown_seen;   /* c2: the notification arrived in this boot */
    uint32_t prev;
} g;

static void flush(void)
{
    if (!g.lose) {
        g.disk = g.mem;
        g.disk_ver = g.mem_ver;
    }
}

static int decide(int same_boot)
{
    bcmbt_start_in in;
    bcmbt_start_out o;
    memset(&in, 0, sizeof(in));
    in.mode = 1; in.proven = 1; in.vmatch = g.mem_ver;
#ifdef START_GLUE_NO_SHUTDOWN_GATE
    in.gates = 1;                      /* 0.0.22.0 order: a shutdown does not stop a start */
#else
    in.gates = (uint8_t)!g.shutdown_seen;   /* c2: no chip start once a shutdown is seen */
#endif
    in.same_boot = (uint8_t)(same_boot && g.boot.started);
    in.st = g.mem;
    bcmbt_start_decide(&in, &o);
    g.prev = (o.decision >> BCMBT_SD_PREV_SHIFT) & 7u;
    if (o.state_w || o.version_w) {
        g.mem = o.st;
        g.mem_ver = 1;
        flush();
    }
    if (o.start)
        bcmbt_start_began(&g.boot);
    return o.start;
}

void g_init(int cas) { memset(&g, 0, sizeof(g)); g.cas = cas; }
int g_boot(void) { g.mem = g.disk; g.mem_ver = g.disk_ver; memset(&g.boot, 0, sizeof(g.boot)); g.shutdown_seen = 0; return decide(0); }
int g_boot_shutdown(void)
{
    g.mem = g.disk; g.mem_ver = g.disk_ver; memset(&g.boot, 0, sizeof(g.boot));
    g.shutdown_seen = 1;
    if (bcmbt_start_point(&g.mem, &g.boot, BCMBT_PT_SHUTDOWN, g.cas))   /* no start yet: no-op */
        flush();
    return decide(0);
}
int g_redecide(void) { return decide(1); }
void g_lose_writes(int on) { g.lose = on; }
uint32_t g_prev_exit(void) { return g.prev; }
size_t g_size(void) { return sizeof(g); }
void g_save(void *b) { memcpy(b, &g, sizeof(g)); }
void g_load(const void *b) { memcpy(&g, b, sizeof(g)); }
const char *g_name(void) { return "current"; }

void g_point(int pt)
{
    bcmbt_start_pt p;
    switch (pt) {
    case G_READY: p = BCMBT_PT_READY; break;
    case G_CLEAN_FAIL: p = BCMBT_PT_CLEAN_FAIL; break;
    case G_D0EXIT: p = BCMBT_PT_EXIT; break;   /* written after the chip stop (N1) */
#ifdef START_GLUE_EXIT_BEFORE_STOP
    /* 0.0.18.0 (a547d97d0) order, for start_walk_red_v017.sh only: the orderly exit was
     * written before the chip stop */
    case G_D0EXIT_STOP: p = BCMBT_PT_EXIT; break;
#endif
    case G_SHUTDOWN: p = BCMBT_PT_SHUTDOWN; break;
    default: return;   /* RUNNING (B1), sleep and resume: nothing to write */
    }
    if (bcmbt_start_point(&g.mem, &g.boot, p, g.cas))
        flush();
}
