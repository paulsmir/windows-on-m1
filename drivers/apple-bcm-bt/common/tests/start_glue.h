/* SPDX-License-Identifier: MIT */
/* Glue under test for the persistent-start boot walk (test_start_walk.c): what the
 * driver does with the start module at each point of a boot, against a simulated
 * registry with an in-memory copy and a disk copy.  Two implementations: start_glue.c
 * (current bcmbt_start) and start_glue_v017.c (the 0.0.17.0 module and driver order,
 * 48c620549, used only to show the walk is RED there: start_walk_red_v017.sh). */
#ifndef START_GLUE_H
#define START_GLUE_H

#include <stddef.h>
#include <stdint.h>

enum {
    G_READY, G_CLEAN_FAIL, G_RUNNING, G_SLEEP, G_RESUME_ALIVE, G_SHUTDOWN, G_D0EXIT,
    G_D0EXIT_STOP,   /* D0Exit begins stopping the chip (BME off, FLR / quiesce); a crash
                      * here is a hang in the stop (cross-review N1) */
};
void g_init(int clear_at_shutdown);   /* empty registry, StartMode 1 proven for this version */
int g_boot(void);                     /* new boot: memory = disk; 1 = the decision started the chip */
int g_boot_shutdown(void);            /* c2: a new boot whose shutdown notification arrives before the
                                       * start decision (shutdown during PnP start); 1 = started anyway */
int g_redecide(void);                 /* resume with a chip re-boot: a new decision in the same boot */
void g_point(int pt);
void g_lose_writes(int on);           /* environment: flushes stop reaching the disk */
uint32_t g_prev_exit(void);           /* last decision's PrevExit, 0xFFFFFFFF = not provided */
size_t g_size(void);
void g_save(void *buf);
void g_load(const void *buf);
const char *g_name(void);

#endif
