/* SPDX-License-Identifier: MIT */
/* See bcmbt_conn.h. */
#include "bcmbt_conn.h"

#include <string.h>

void bcmbt_conn_clear_all(bcmbt_conn *t)
{
    memset(t, 0, sizeof(*t));
}

void bcmbt_conn_clear(bcmbt_conn *t, const uint8_t addr[6])
{
    uint32_t i;
    for (i = 0; i < BCMBT_CONN_SLOTS; i++) {
        if (t->valid[i] && memcmp(t->addr[i], addr, 6) == 0) {
            t->valid[i] = 0;
            memset(t->addr[i], 0, 6);
        }
    }
}

void bcmbt_conn_request(bcmbt_conn *t, const uint8_t addr[6], uint8_t type)
{
    uint32_t i, slot = 0, oldest = 0xffffffffu;
    bcmbt_conn_clear(t, addr);                 /* a newer request supersedes the older one */
    for (i = 0; i < BCMBT_CONN_SLOTS; i++) {
        if (!t->valid[i]) {
            slot = i;
            break;
        }
        if (t->age[i] < oldest) {
            oldest = t->age[i];
            slot = i;
        }
    }
    t->valid[slot] = 1;
    t->type[slot] = type;
    memcpy(t->addr[slot], addr, 6);
    t->age[slot] = ++t->clock;
}

int bcmbt_conn_accept_ok(const bcmbt_conn *t, const uint8_t addr[6])
{
    uint32_t i;
    for (i = 0; i < BCMBT_CONN_SLOTS; i++)
        if (t->valid[i] && memcmp(t->addr[i], addr, 6) == 0)
            return t->type[i] == BCMBT_CONN_TYPE_ACL;   /* at most one entry per address */
    return 0;
}

int bcmbt_conn_event(bcmbt_conn *t, const uint8_t *ev, size_t len)
{
    if (!t || !ev || len < 2 || (size_t)ev[1] + 2u != len)
        return 0;
    if (ev[0] == 0x04 && ev[1] == 10) {        /* Connection Request */
        bcmbt_conn_request(t, ev + 2, ev[11]);
        return 1;
    }
    if ((ev[0] == 0x03 && ev[1] == 11) || (ev[0] == 0x2c && ev[1] == 17)) {
        bcmbt_conn_clear(t, ev + 5);           /* (Synchronous) Connection Complete */
        return 1;
    }
    return 0;
}
