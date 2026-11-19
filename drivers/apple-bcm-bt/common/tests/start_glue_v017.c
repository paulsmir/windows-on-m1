/* SPDX-License-Identifier: MIT */
/* start_glue.h over the 0.0.17.0 module (48c620549) and its driver order: decision (pend)
 * before the chip, READY / CLEAN_FAIL after the bring-up, RUNNING before the child, RESUME
 * only on a firmware-alive resume, D0EXIT in D0Exit, no shutdown notification.  Compiled
 * only by start_walk_red_v017.sh against that commit's bcmbt_start.{c,h}. */
#include <string.h>

#include "bcmbt_start.h"   /* the 48c620549 header, from the script's directory */
#include "start_glue.h"

static struct {
    bcmbt_start_state disk, mem;
    uint8_t disk_ver, mem_ver, persistent;
    int lose;
} g;

static void flush(void)
{
    if (!g.lose) {
        g.disk = g.mem;
        g.disk_ver = g.mem_ver;
    }
}

static int decide(void)
{
    bcmbt_start_in in;
    bcmbt_start_out o;
    memset(&in, 0, sizeof(in));
    in.mode = 1; in.proven = 1; in.gates = 1; in.vmatch = g.mem_ver;
    in.st = g.mem;
    bcmbt_start_decide(&in, &o);
    if (o.state_w || o.version_w) {
        g.mem = o.st;
        g.mem_ver = 1;
        flush();
    }
    g.persistent = o.start;
    return o.start;
}

void g_init(int cas) { (void)cas; memset(&g, 0, sizeof(g)); }
int g_boot(void) { g.mem = g.disk; g.mem_ver = g.disk_ver; g.persistent = 0; return decide(); }
int g_boot_shutdown(void) { return g_boot(); }   /* 0.0.17.0 had no shutdown notification */
int g_redecide(void) { return decide(); }
void g_lose_writes(int on) { g.lose = on; }
uint32_t g_prev_exit(void) { return 0xFFFFFFFFu; }
size_t g_size(void) { return sizeof(g); }
void g_save(void *b) { memcpy(b, &g, sizeof(g)); }
void g_load(const void *b) { memcpy(&g, b, sizeof(g)); }
const char *g_name(void) { return "0.0.17.0 (48c620549)"; }

void g_point(int pt)
{
    bcmbt_start_ev e;
    if (!g.persistent)
        return;
    switch (pt) {
    case G_READY: e = BCMBT_EV_READY; break;
    case G_CLEAN_FAIL: e = BCMBT_EV_CLEAN_FAIL; break;
    case G_RUNNING: e = BCMBT_EV_RUNNING; break;
    case G_RESUME_ALIVE: e = BCMBT_EV_RESUME; break;
    case G_SLEEP: case G_D0EXIT: case G_D0EXIT_STOP: e = BCMBT_EV_D0EXIT; break;   /* exit before the stop */
    default: return;   /* no shutdown notification in 0.0.17.0 */
    }
    if (bcmbt_start_event(&g.mem, e))
        flush();
}
