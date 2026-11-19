/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_lescan.c (0.0.16.0 reconnection receipts).  Invariants:
 *  1. address classes from Address_Type and the two top bits of the address;
 *  2. legacy, extended and directed reports counted by event type, class, connectable,
 *     discoverable flag, HID shape; several reports per event; a record that does not fit
 *     is bad and ends the walk; nothing is read past the event;
 *  3. distinct advertisers counted once; reports matched to the white list, the last
 *     direct create and the last connected peer;
 *  4. stack commands decoded (scan parameters/enable, create, white/resolving lists);
 *  5. no receipt word equals an address byte pattern of the test addresses (the module
 *     exposes counts only) and every name is unique and short;
 *  6. truncated events and commands of every length are harmless (ASan). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_lescan.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static const uint8_t A_PUB[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
static const uint8_t A_STATIC[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0xC6 };  /* top bits 11 */
static const uint8_t A_RPA[6] = { 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x4f };     /* 01 */
static const uint8_t A_NRPA[6] = { 0x1a, 0x1b, 0x1c, 0x1d, 0x1e, 0x2f };    /* 00 */

/* one legacy report event: 3E len 02 01 evt atype addr dlen data rssi */
static size_t adv(uint8_t *ev, uint8_t evt, uint8_t at, const uint8_t *a, const uint8_t *d, uint8_t dl)
{
    size_t n = 0;
    ev[n++] = 0x3e; ev[n++] = 0; ev[n++] = 0x02; ev[n++] = 1;
    ev[n++] = evt; ev[n++] = at; memcpy(ev + n, a, 6); n += 6;
    ev[n++] = dl;
    if (dl)
        memcpy(ev + n, d, dl);
    n += dl;
    ev[n++] = 0xc0;   /* rssi */
    ev[1] = (uint8_t)(n - 2);
    return n;
}

static size_t cmd(uint8_t *c, uint16_t op, const uint8_t *p, uint8_t pl)
{
    c[0] = (uint8_t)op; c[1] = (uint8_t)(op >> 8); c[2] = pl;
    if (pl)
        memcpy(c + 3, p, pl);
    return 3u + pl;
}

int main(void)
{
    bcmbt_lescan l;
    uint8_t ev[300], c[64];
    size_t n, i, j;
    static const uint8_t flags_gen[3] = { 2, 0x01, 0x06 };                  /* LE General Disc + BR/EDR not supp */
    static const uint8_t hid_nondisc[7] = { 2, 0x01, 0x04, 3, 0x03, 0x12, 0x18 }; /* flags w/o disc, UUID 1812 */
    static const uint8_t mouse_app[4] = { 3, 0x19, 0xc2, 0x03 };            /* appearance 0x03C2 */

    /* 1 */
    CHECK(bcmbt_lescan_class(0, A_PUB) == BCMBT_LES_PUBLIC);
    CHECK(bcmbt_lescan_class(1, A_STATIC) == BCMBT_LES_STATIC);
    CHECK(bcmbt_lescan_class(1, A_RPA) == BCMBT_LES_RESOLVABLE);
    CHECK(bcmbt_lescan_class(1, A_NRPA) == BCMBT_LES_NONRESOLVABLE);
    {
        static const uint8_t r10[6] = { 0, 0, 0, 0, 0, 0x80 };
        CHECK(bcmbt_lescan_class(1, r10) == BCMBT_LES_RESERVED);
    }
    CHECK(bcmbt_lescan_class(2, A_PUB) == BCMBT_LES_IDENTITY && bcmbt_lescan_class(3, A_PUB) == BCMBT_LES_IDENTITY);
    CHECK(bcmbt_lescan_class(0xff, A_PUB) == BCMBT_LES_OTHER);

    /* 2: legacy reports */
    bcmbt_lescan_init(&l, 0x1234u);
    n = adv(ev, 0, 1, A_STATIC, hid_nondisc, sizeof(hid_nondisc));   /* HID mouse reconnect shape */
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 0, 0, A_PUB, flags_gen, sizeof(flags_gen));          /* discoverable, not HID */
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 1, 0, A_PUB, NULL, 0);                               /* ADV_DIRECT_IND */
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 3, 1, A_NRPA, flags_gen, sizeof(flags_gen));         /* non-connectable */
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 4, 1, A_RPA, mouse_app, sizeof(mouse_app));          /* scan response, HID appearance */
    bcmbt_lescan_event(&l, ev, n);
    CHECK(l.reports == 5 && l.bad_reports == 0 && l.ext_reports == 0);
    CHECK(l.evt[0] == 2 && l.evt[1] == 1 && l.evt[3] == 1 && l.evt[4] == 1);
    CHECK(l.addr[BCMBT_LES_PUBLIC] == 2 && l.addr[BCMBT_LES_STATIC] == 1 && l.addr[BCMBT_LES_NONRESOLVABLE] == 1 &&
          l.addr[BCMBT_LES_RESOLVABLE] == 1);
    CHECK(l.conn_addr[BCMBT_LES_PUBLIC] == 2 && l.conn_addr[BCMBT_LES_STATIC] == 1 && l.conn_addr[BCMBT_LES_NONRESOLVABLE] == 0);
    CHECK(l.conn_nondisc == 2);   /* the HID one and the directed one */
    CHECK(l.hid_conn_nondisc == 1 && l.hid_conn_disc == 0 && l.hid_other == 1);
    CHECK(l.hid_addr_mask == ((1u << BCMBT_LES_STATIC) | (1u << BCMBT_LES_RESOLVABLE)));
    CHECK(l.dist_n == 4);         /* A_PUB twice */
    /* two reports in one event, second truncated -> one counted, one bad */
    {
        size_t k = 0;
        ev[k++] = 0x3e; ev[k++] = 0; ev[k++] = 0x02; ev[k++] = 2;
        ev[k++] = 0; ev[k++] = 0; memcpy(ev + k, A_PUB, 6); k += 6; ev[k++] = 0; ev[k++] = 0xc0;
        ev[k++] = 0; ev[k++] = 0; memcpy(ev + k, A_PUB, 6); k += 6; ev[k++] = 9; ev[k++] = 1;   /* dlen 9, 1 byte */
        ev[1] = (uint8_t)(k - 2);
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.reports == 6 && l.bad_reports == 1);
    }
    /* extended report: connectable legacy-PDU bit, static random, HID UUID, not discoverable */
    {
        size_t k = 0;
        ev[k++] = 0x3e; ev[k++] = 0; ev[k++] = 0x0d; ev[k++] = 1;
        ev[k++] = 0x13; ev[k++] = 0;            /* connectable | scannable | legacy */
        ev[k++] = 1; memcpy(ev + k, A_STATIC, 6); k += 6;
        ev[k++] = 1; ev[k++] = 0; ev[k++] = 0xff; ev[k++] = 0x7f; ev[k++] = 0xc0;
        ev[k++] = 0; ev[k++] = 0; ev[k++] = 0; memset(ev + k, 0, 6); k += 6;
        ev[k++] = sizeof(hid_nondisc); memcpy(ev + k, hid_nondisc, sizeof(hid_nondisc)); k += sizeof(hid_nondisc);
        ev[1] = (uint8_t)(k - 2);
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.ext_reports == 1 && l.reports == 7 && l.evt[0] == 4 && l.hid_conn_nondisc == 2);
        /* directed extended report */
        ev[4] = 0x15;   /* connectable | directed | legacy */
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.evt[1] == 2 && l.ext_reports == 2);
    }
    /* LE Directed Advertising Report 0x0B */
    {
        size_t k = 0;
        ev[k++] = 0x3e; ev[k++] = 0; ev[k++] = 0x0b; ev[k++] = 1;
        ev[k++] = 1; ev[k++] = 1; memcpy(ev + k, A_RPA, 6); k += 6;
        ev[k++] = 1; memcpy(ev + k, A_RPA, 6); k += 6; ev[k++] = 0xc0;
        ev[1] = (uint8_t)(k - 2);
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.direct_reports == 1 && l.evt[1] == 3);
    }

    /* 3/4: commands and matching */
    bcmbt_lescan_init(&l, 7u);
    {
        static const uint8_t sp[7] = { 0, 0x60, 0x00, 0x30, 0x00, 0x00, 0x01 };   /* passive, own public, filter 1 */
        n = cmd(c, 0x200b, sp, 7);
        bcmbt_lescan_command(&l, c, n);
        CHECK(l.scan_prm == (0u | 1u << 8 | 0u << 16 | 1u << 24) && l.scan_iw == (0x60u | 0x30u << 16));
    }
    {
        static const uint8_t xp[8] = { 1, 0, 0x01, 1, 0x20, 0x00, 0x10, 0x00 };   /* own random, active, 1M */
        n = cmd(c, 0x2041, xp, 8);
        bcmbt_lescan_command(&l, c, n);
        CHECK(l.scan_prm == (1u | 0u << 8 | 1u << 16 | 2u << 24) && l.scan_iw == (0x20u | 0x10u << 16));
    }
    {
        static const uint8_t on[2] = { 1, 1 }, off[2] = { 0, 0 };
        n = cmd(c, 0x200c, on, 2); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x200c, off, 2); bcmbt_lescan_command(&l, c, n);
        CHECK(l.scan_on == 1 && l.scan_off == 1 && l.scan_dup_last == 0);
    }
    {
        uint8_t wl[7];
        wl[0] = 1; memcpy(wl + 1, A_STATIC, 6);
        n = cmd(c, 0x2010, NULL, 0); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x2011, wl, 7); bcmbt_lescan_command(&l, c, n);
        bcmbt_lescan_command(&l, c, n);   /* same entry twice: one slot */
        CHECK(l.wl_clear == 1 && l.wl_add == 2 && l.wl_n == 1 && l.wl_add_mask == (1u << BCMBT_LES_STATIC));
    }
    {   /* create with filter policy 1 (white list): class 0xFF */
        uint8_t cc[25];
        memset(cc, 0, sizeof(cc));
        cc[4] = 1; cc[12] = 0;
        n = cmd(c, 0x200d, cc, 25); bcmbt_lescan_command(&l, c, n);
        CHECK(l.create == 1 && l.create_last == (1u | 0u << 8 | 0u << 16 | 0xFFu << 24) && !l.cc_valid);
        cc[4] = 0; cc[5] = 0; memcpy(cc + 6, A_PUB, 6);
        n = cmd(c, 0x200d, cc, 25); bcmbt_lescan_command(&l, c, n);
        CHECK(l.create == 2 && l.cc_valid && (l.create_last >> 24) == BCMBT_LES_PUBLIC);
    }
    n = adv(ev, 0, 1, A_STATIC, hid_nondisc, sizeof(hid_nondisc));
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 0, 0, A_PUB, NULL, 0);
    bcmbt_lescan_event(&l, ev, n);
    n = adv(ev, 0, 1, A_RPA, NULL, 0);
    bcmbt_lescan_event(&l, ev, n);
    CHECK(l.from_wl == 1 && l.from_cc == 1 && l.from_peer == 0);
    {   /* LE Connection Complete from the white-listed static peer, then its adverts */
        size_t k = 0;
        ev[k++] = 0x3e; ev[k++] = 19; ev[k++] = 0x01; ev[k++] = 0; ev[k++] = 0x40; ev[k++] = 0x00;
        ev[k++] = 0; ev[k++] = 1; memcpy(ev + k, A_STATIC, 6); k += 6;
        memset(ev + k, 0, 7); k += 7;
        CHECK(k == 21);
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.conn_ok == 1 && l.conn_from_wl == 1 && l.conn_peer_mask == (1u << BCMBT_LES_STATIC) &&
              l.conn_role_mask == 1u);
        ev[3] = 0x3e;   /* failed complete */
        bcmbt_lescan_event(&l, ev, k);
        CHECK(l.conn_fail == 1 && l.conn_ok == 1);
        n = adv(ev, 0, 1, A_STATIC, NULL, 0);
        bcmbt_lescan_event(&l, ev, n);
        CHECK(l.from_peer == 1 && l.from_peer_conn == 1 && l.from_wl == 2);
    }
    {
        uint8_t rm[7];
        rm[0] = 1; memcpy(rm + 1, A_STATIC, 6);
        n = cmd(c, 0x2012, rm, 7); bcmbt_lescan_command(&l, c, n);
        CHECK(l.wl_remove == 1 && l.wl_n == 0);
        n = adv(ev, 0, 1, A_STATIC, NULL, 0);
        bcmbt_lescan_event(&l, ev, n);
        CHECK(l.from_wl == 2);
    }
    {
        static const uint8_t one[1] = { 1 };
        uint8_t rl[39];
        memset(rl, 0, sizeof(rl));
        n = cmd(c, 0x2027, rl, 39); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x2029, NULL, 0); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x202d, one, 1); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x2005, rl, 6); bcmbt_lescan_command(&l, c, n);
        n = cmd(c, 0x200e, NULL, 0); bcmbt_lescan_command(&l, c, n);
        CHECK(l.rl_add == 1 && l.rl_clear == 1 && l.rl_enable_last == 1 && l.rand_addr == 1 && l.create_cancel == 1);
    }

    /* 4b (next package, EXP2738 gaps): radio-activity parameters of admitted-or-asked
     * commands and of LE connection events - numbers only */
    {
        bcmbt_lescan r;
        uint8_t ev2[40];
        bcmbt_lescan_init(&r, 3u);
        CHECK(r.rad_scan_enable == 0xffu && r.rad_adv_enable == 0xffu && r.rad_scan_types == 0xffffu);
        {
            static const uint8_t se[1] = { 3 }, ps[4] = { 0x00, 0x08, 0x12, 0x00 }, is[4] = { 0x00, 0x10, 0x24, 0x00 },
                                 it[1] = { 1 }, pt[1] = { 0 }, en[1] = { 1 },
                                 adv[15] = { 0xa0, 0x00, 0x40, 0x06, 0x00, 0x01, 0, 0, 0, 0, 0, 0, 0, 0x07, 0x00 };
            n = cmd(c, 0x0c1a, se, 1); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x0c1c, ps, 4); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x0c1e, is, 4); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x0c43, it, 1); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x0c47, pt, 1); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x2006, adv, 15); bcmbt_lescan_command(&r, c, n);
            n = cmd(c, 0x200a, en, 1); bcmbt_lescan_command(&r, c, n);
            CHECK(r.rad_scan_enable == 3);
            CHECK(r.rad_page_iw == (0x0800u | 0x0012u << 16) && r.rad_inq_iw == (0x1000u | 0x0024u << 16));
            CHECK(r.rad_scan_types == (1u | 0u << 8));
            CHECK(r.rad_adv_interval == (0x00a0u | 0x0640u << 16));
            CHECK(r.rad_adv_type_own == (0u | 1u << 8 | 0u << 16));
            CHECK(r.rad_adv_enable == 1);
            n = cmd(c, 0x0c1c, ps, 3); bcmbt_lescan_command(&r, c, n);   /* malformed: kept */
            CHECK(r.rad_page_iw == (0x0800u | 0x0012u << 16));
        }
        {   /* LE Connection Complete: interval 12 (15 ms), latency 4, timeout 200 */
            size_t k = 0;
            ev2[k++] = 0x3e; ev2[k++] = 19; ev2[k++] = 0x01; ev2[k++] = 0; ev2[k++] = 0x40; ev2[k++] = 0;
            ev2[k++] = 0; ev2[k++] = 1; memcpy(ev2 + k, A_STATIC, 6); k += 6;
            ev2[k++] = 12; ev2[k++] = 0; ev2[k++] = 4; ev2[k++] = 0; ev2[k++] = 200; ev2[k++] = 0; ev2[k++] = 0;
            bcmbt_lescan_event(&r, ev2, k);
            CHECK(r.rad_conn_iv_lat == (12u | 4u << 16) && r.rad_conn_timeout == 200u && r.rad_conn_updates == 0);
            /* Connection Update Complete: interval 6, latency 9, timeout 300 */
            k = 0;
            ev2[k++] = 0x3e; ev2[k++] = 10; ev2[k++] = 0x03; ev2[k++] = 0; ev2[k++] = 0x40; ev2[k++] = 0;
            ev2[k++] = 6; ev2[k++] = 0; ev2[k++] = 9; ev2[k++] = 0; ev2[k++] = 0x2c; ev2[k++] = 0x01;
            bcmbt_lescan_event(&r, ev2, k);
            CHECK(r.rad_conn_iv_lat == (6u | 9u << 16) && r.rad_conn_timeout == 300u && r.rad_conn_updates == 1);
            ev2[3] = 0x3b;   /* failed update: nothing changes */
            bcmbt_lescan_event(&r, ev2, k);
            CHECK(r.rad_conn_iv_lat == (6u | 9u << 16) && r.rad_conn_updates == 1);
        }
    }

    /* 5: names unique, short, non-empty; words readable */
    for (i = 0; i < BCMBT_LES_WORDS; i++) {
        const char *a = bcmbt_lescan_name((unsigned)i);
        CHECK(a && a[0] && strlen(a) <= 20);
        for (j = 0; j < i; j++)
            CHECK(strcmp(a, bcmbt_lescan_name((unsigned)j)) != 0);
        (void)bcmbt_lescan_word(&l, (unsigned)i);
    }
    CHECK(bcmbt_lescan_name(BCMBT_LES_WORDS) == NULL && bcmbt_lescan_word(&l, BCMBT_LES_WORDS) == 0);
    {   /* no word carries 4 consecutive bytes of a test address (counts only) */
        const uint8_t *as[4] = { A_PUB, A_STATIC, A_RPA, A_NRPA };
        for (i = 0; i < BCMBT_LES_WORDS; i++) {
            uint32_t w = bcmbt_lescan_word(&l, (unsigned)i);
            for (j = 0; j < 4; j++) {
                size_t o;
                for (o = 0; o + 4 <= 6; o++)
                    CHECK(w != ((uint32_t)as[j][o] | (uint32_t)as[j][o + 1] << 8 |
                                (uint32_t)as[j][o + 2] << 16 | (uint32_t)as[j][o + 3] << 24));
            }
        }
    }

    /* 6: every truncation of every event/command shape */
    {
        uint8_t big[64];
        size_t k;
        n = adv(ev, 0, 1, A_STATIC, hid_nondisc, sizeof(hid_nondisc));
        for (k = 0; k <= n; k++) {
            uint8_t *t = malloc(k ? k : 1);
            CHECK(t);
            memcpy(t, ev, k);
            bcmbt_lescan_event(&l, t, k);
            if (k >= 2) {   /* also with a consistent length byte */
                t[1] = (uint8_t)(k - 2);
                bcmbt_lescan_event(&l, t, k);
            }
            free(t);
        }
        memset(big, 0xff, sizeof(big));
        for (k = 0; k < 0x100; k++) {
            uint16_t ops[] = { 0x200b, 0x2041, 0x200c, 0x2042, 0x200d, 0x2043, 0x2011, 0x2012, 0x202d };
            size_t m;
            for (m = 0; m < sizeof(ops) / sizeof(ops[0]); m++) {
                size_t pl;
                for (pl = 0; pl <= 40; pl++) {
                    uint8_t *t = malloc(3 + pl);
                    CHECK(t);
                    t[0] = (uint8_t)ops[m]; t[1] = (uint8_t)(ops[m] >> 8); t[2] = (uint8_t)pl;
                    memset(t + 3, (int)k, pl);
                    bcmbt_lescan_command(&l, t, 3 + pl);
                    free(t);
                }
            }
            {   /* sub-events with garbage bodies */
                uint8_t *t = malloc(40);
                CHECK(t);
                t[0] = 0x3e; t[1] = 38; t[2] = (uint8_t)k; memset(t + 3, (int)k, 37);
                bcmbt_lescan_event(&l, t, 40);
                free(t);
            }
        }
        bcmbt_lescan_event(&l, NULL, 10);
        bcmbt_lescan_command(&l, NULL, 10);
    }
    CHECK(BCMBT_LES_WORDS == 75u);
    printf("bcmbt_lescan: all tests passed (%u receipt words)\n", (unsigned)BCMBT_LES_WORDS);
    return 0;
}
