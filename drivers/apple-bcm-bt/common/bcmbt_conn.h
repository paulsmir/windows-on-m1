/* SPDX-License-Identifier: MIT */
/*
 * Pending incoming BR/EDR connection requests (0.0.11.0, re-review finding 3a), as a small
 * state table: per peer address at most one entry, the newest request.
 *
 *   event / command                      effect on the address's entry
 *   Connection Request (ev 0x04), type T  replace: entry = T (ACL 1, SCO 0, eSCO 2, other)
 *   Accept_Connection_Request admitted    none (the entry stays until the outcome)
 *   Reject_Connection_Request admitted    clear
 *   Connection Complete (ev 0x03)         clear (success, failure or accept timeout)
 *   Synchronous Connection Complete (0x2C) clear
 *   Reset admitted, D0Exit / power loss   clear all
 *
 * Accept is admitted only while the address's entry exists and is ACL.  Table full: the
 * oldest entry (any address) is evicted, so its accept is refused (fail closed).  Event
 * layouts (Core specification, as recalled, not on this host): Connection Request
 * BD_ADDR(6) CoD(3) Link_Type(1); Connection Complete Status(1) Handle(2) BD_ADDR(6)
 * Link_Type(1) Encryption(1); Synchronous Connection Complete Status(1) Handle(2)
 * BD_ADDR(6) ... (17 bytes).  Addresses live in memory only, never in a receipt.
 */
#ifndef BCMBT_CONN_H
#define BCMBT_CONN_H

#include "bcmbt_wire.h"

#define BCMBT_CONN_SLOTS 4u
#define BCMBT_CONN_TYPE_SCO  0x00u
#define BCMBT_CONN_TYPE_ACL  0x01u
#define BCMBT_CONN_TYPE_ESCO 0x02u

typedef struct bcmbt_conn {
    uint8_t valid[BCMBT_CONN_SLOTS], type[BCMBT_CONN_SLOTS];
    uint8_t addr[BCMBT_CONN_SLOTS][6];
    uint32_t age[BCMBT_CONN_SLOTS];
    uint32_t clock;
} bcmbt_conn;

void bcmbt_conn_clear_all(bcmbt_conn *t);
void bcmbt_conn_request(bcmbt_conn *t, const uint8_t addr[6], uint8_t type);
void bcmbt_conn_clear(bcmbt_conn *t, const uint8_t addr[6]);
/* 1 = an Accept for addr may pass (pending ACL request), else 0 */
int bcmbt_conn_accept_ok(const bcmbt_conn *t, const uint8_t addr[6]);
/* A controller event (raw, no H4 byte): request / complete / sync complete.  1 = used. */
int bcmbt_conn_event(bcmbt_conn *t, const uint8_t *ev, size_t len);

#endif
