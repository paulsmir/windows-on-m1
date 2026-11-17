/* SPDX-License-Identifier: MIT */
/*
 * Controller capability replies the host stack received (B5 lead for BthMini 18): the
 * raw return parameters of the controller's Command Complete (status 0) for
 *   0x1002 Read Local Supported Commands  (64 octets),
 *   0x1003 Read Local Supported Features  (8 octets, LMP page 0),
 *   0x1004 Read Local Extended Features   (pages 0..3: 8 octets each, max page),
 *   0x2003 LE Read Local Supported Features (8 octets).
 * Exactly what the stack saw; written as REG_BINARY receipts and decoded off-line by
 * tools/bt/bt_caps_decode.py.  Chip capabilities only: no address, no key, no name.
 */
#ifndef BCMBT_CAPS_H
#define BCMBT_CAPS_H

#include "bcmbt_wire.h"

#define BCMBT_CAPS_EXT_PAGES 4u

typedef struct bcmbt_caps {
    uint8_t commands[64];
    uint8_t features[8];
    uint8_t ext[BCMBT_CAPS_EXT_PAGES][8];
    uint8_t le_features[8];
    uint8_t have_commands, have_features, have_le;
    uint8_t ext_valid;      /* bit n = page n captured */
    uint8_t ext_max_page;   /* Max_Page_Number of the last 0x1004 reply */
    uint32_t updates;       /* replies captured (a re-read overwrites) */
    /* Read_BD_ADDR (0x1009) replies the stack received, compared with the address the
     * driver left in the controller at setup (BthMini 18 lead, 0.0.9.0).  Counts only:
     * the address itself is never stored here or written as a receipt. */
    uint32_t bdaddr_reads, bdaddr_same, bdaddr_diff;
} bcmbt_caps;

void bcmbt_caps_init(bcmbt_caps *c);
/* One controller event (raw, no H4 byte).  Returns 1 when it updated *c, else 0. */
int bcmbt_caps_event(bcmbt_caps *c, const uint8_t *ev, size_t len);
/* Read_BD_ADDR Command Complete (status 0, 6 octets) against *expect (wire order, the
 * address set or kept at setup; NULL = unknown -> counted as a read only).  Returns 1 when
 * the event was a Read_BD_ADDR reply. */
int bcmbt_caps_bdaddr_event(bcmbt_caps *c, const uint8_t *expect, const uint8_t *ev, size_t len);

#endif
