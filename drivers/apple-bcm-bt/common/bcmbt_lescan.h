/* SPDX-License-Identifier: MIT */
/*
 * LE scan and reconnection receipts (0.0.16.0, EXP2676: a bonded LE mouse did not
 * reconnect after a guest restart, while it did after a radio toggle).
 *
 * Two sides, counts only:
 *  - what the controller heard: LE Advertising Reports (legacy 0x02, extended 0x0D,
 *    directed 0x0B) by event type and by address class (public / static random /
 *    resolvable private / non-resolvable private / resolved identity), whether a
 *    connectable report carried a discoverable flag, whether it looked like a HID device
 *    (16-bit UUID 0x1812 or a HID appearance), and how many distinct advertisers;
 *  - what the host stack asked for: LE scan parameters (scan type, filter policy, own
 *    address type, interval/window), scan enable, LE Create Connection (filter policy,
 *    peer address type and class), the filter accept (white) list, the resolving list,
 *    address resolution, random address and privacy mode commands; and the LE
 *    connections that completed.
 * Matching (did the device the stack wants advertise?) uses salted 32-bit hashes of the
 * addresses kept in memory for this driver instance only.  No address, no hash, no
 * advertising data and no name is ever written as a receipt: only the counters below.
 *
 * Layouts (Core specification Vol 4 Part E as recalled, UNVERIFIED: not on this host;
 * same recall as Linux hci_event.c / hci_sync.c usage):
 *   0x02 report: Event_Type 1, Address_Type 1, Address 6, Data_Length 1, Data, RSSI 1
 *   0x0D report: Event_Type 2, Address_Type 1, Address 6, Primary_PHY 1, Secondary_PHY 1,
 *                SID 1, TX_Power 1, RSSI 1, Periodic_Interval 2, Direct_Address_Type 1,
 *                Direct_Address 6, Data_Length 1, Data
 *   0x0B report: Event_Type 1, Address_Type 1, Address 6, Direct_Address_Type 1,
 *                Direct_Address 6, RSSI 1
 *   0x01 LE Connection Complete: Status, Handle 2, Role, Peer_Address_Type, Peer_Address 6, ...
 *   0x0A Enhanced: same start, then Local RPA 6, Peer RPA 6, ...
 * Several reports per event are walked as consecutive records (as Linux does); a record
 * that does not fit is counted as bad and ends the walk.
 */
#ifndef BCMBT_LESCAN_H
#define BCMBT_LESCAN_H

#include "bcmbt_wire.h"

/* Address classes */
enum {
    BCMBT_LES_PUBLIC = 0,        /* Address_Type 0 */
    BCMBT_LES_STATIC = 1,        /* random, two top bits 11 */
    BCMBT_LES_RESOLVABLE = 2,    /* random, 01 */
    BCMBT_LES_NONRESOLVABLE = 3, /* random, 00 */
    BCMBT_LES_RESERVED = 4,      /* random, 10 */
    BCMBT_LES_IDENTITY = 5,      /* Address_Type 2/3: controller resolved an RPA */
    BCMBT_LES_OTHER = 6,         /* anonymous (0xFF) or unknown type */
    BCMBT_LES_CLASSES = 7
};
/* Report event types (legacy numbering; extended reports mapped from their bits) */
enum {
    BCMBT_LES_ADV_IND = 0, BCMBT_LES_ADV_DIRECT_IND = 1, BCMBT_LES_ADV_SCAN_IND = 2,
    BCMBT_LES_ADV_NONCONN_IND = 3, BCMBT_LES_SCAN_RSP = 4, BCMBT_LES_EVT_OTHER = 5,
    BCMBT_LES_EVTS = 6
};

#define BCMBT_LES_DISTINCT 64u
#define BCMBT_LES_WL 16u

typedef struct bcmbt_lescan {
    uint32_t salt;                      /* per instance; hashes never leave memory */
    /* reports */
    uint32_t reports, ext_reports, direct_reports, bad_reports;
    uint32_t evt[BCMBT_LES_EVTS];
    uint32_t addr[BCMBT_LES_CLASSES];
    uint32_t conn_addr[BCMBT_LES_CLASSES];   /* connectable reports by class */
    uint32_t conn_nondisc;              /* connectable, no LE Limited/General Discoverable flag */
    uint32_t hid_conn_disc, hid_conn_nondisc, hid_other;
    uint32_t hid_addr_mask;             /* bit = class of a HID-looking report */
    /* distinct advertisers (hash table, memory only) */
    uint32_t dist_hash[BCMBT_LES_DISTINCT];
    uint8_t dist_flags[BCMBT_LES_DISTINCT];  /* 1 connectable, 2 connectable+nondisc, 4 HID */
    uint32_t dist_n, dist_over;
    /* reports from a peer the stack named */
    uint32_t wl_hash[BCMBT_LES_WL];
    uint32_t wl_n, wl_over;
    uint32_t cc_hash, cc_valid;         /* peer of the last direct (filter policy 0) create */
    uint32_t peer_hash, peer_valid;     /* peer of the last LE connection completed */
    uint32_t from_wl, from_cc, from_peer, from_peer_conn;
    /* stack commands (asked; the verdict is in the command log) */
    uint32_t scan_prm;      /* last 200B/2041: type | filter << 8 | own << 16 | src << 24 (1 legacy, 2 ext); 0 none */
    uint32_t scan_iw;       /* interval | window << 16 of the same (first PHY of 2041) */
    uint32_t scan_on, scan_off, scan_dup_last;   /* dup_last 0xFF = none */
    uint32_t create, create_ext, create_cancel;
    uint32_t create_last;   /* filter | peer_type << 8 | own << 16 | peer class << 24 (class 0xFF with filter 1) */
    uint32_t wl_clear, wl_add, wl_remove, wl_add_mask;   /* mask = classes added */
    uint32_t rl_add, rl_remove, rl_clear, rl_enable_last; /* enable_last 0xFF = never */
    uint32_t rpa_timeout, privacy_mode, rand_addr;
    /* LE connection completes (0x01 / 0x0A) */
    uint32_t conn_ok, conn_fail, conn_peer_mask, conn_role_mask, conn_from_wl;
    /* next package (EXP2738 gaps): radio activity the stack set up, numbers only.  Last
     * value asked (the verdict is in the command log), 0xFF / 0xFFFF / 0 = none yet:
     * Write_Scan_Enable; page and inquiry scan activity (interval | window << 16, 0.625 ms
     * slots); scan types (inquiry | page << 8, 0 standard, 1 interlaced); legacy advertising
     * interval (min | max << 16) and type | own address type << 8 | filter policy << 16;
     * advertising enable (0x200A, or 0x2039's Enable); the LE connection parameters of the
     * last successful Connection Complete / Update Complete (interval | latency << 16, 1.25 ms
     * slots; supervision timeout, 10 ms) and the number of successful updates. */
    uint32_t rad_scan_enable, rad_page_iw, rad_inq_iw, rad_scan_types;
    uint32_t rad_adv_interval, rad_adv_type_own, rad_adv_enable;
    uint32_t rad_conn_iv_lat, rad_conn_timeout, rad_conn_updates;
} bcmbt_lescan;

void bcmbt_lescan_init(bcmbt_lescan *l, uint32_t salt);
/* A controller event (raw, no H4 byte); anything but an LE Meta event is ignored. */
void bcmbt_lescan_event(bcmbt_lescan *l, const uint8_t *ev, size_t len);
/* A stack command (raw, no H4 byte), whatever the policy verdict. */
void bcmbt_lescan_command(bcmbt_lescan *l, const uint8_t *cmd, size_t len);
/* Address class of an Address_Type and a wire-order (little-endian) address. */
unsigned bcmbt_lescan_class(uint8_t addr_type, const uint8_t *addr);

/* Receipts: BCMBT_LES_WORDS counters, i-th value and name (ASCII, <= 20 chars). */
#define BCMBT_LES_WORDS 75u
uint32_t bcmbt_lescan_word(const bcmbt_lescan *l, unsigned i);
const char *bcmbt_lescan_name(unsigned i);

#endif
