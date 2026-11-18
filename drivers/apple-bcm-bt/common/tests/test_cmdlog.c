/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_cmdlog.c: every refused opcode is kept (16 distinct + counts +
 * last), the first 64 stack commands keep their order and get the status of their own
 * Command Complete/Status, out-of-order and duplicate replies land on the right entry,
 * and every non-zero controller status is named even past the sequence (0.0.7.0). */
#include <stdio.h>
#include <stdlib.h>

#include "../bcmbt_cmdlog.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static void cc(bcmbt_cmdlog *l, uint16_t op, uint8_t status)
{
    uint8_t e[6] = { 0x0e, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), status };
    bcmbt_cmdlog_event(l, e, sizeof(e));
}

int main(void)
{
    bcmbt_cmdlog l;
    unsigned i;
    bcmbt_cmdlog_init(&l);
    bcmbt_cmdlog_sent(&l, 0x0c03);          /* Reset */
    bcmbt_cmdlog_sent(&l, 0x1001);
    bcmbt_cmdlog_refused(&l, 0x100c);
    bcmbt_cmdlog_sent(&l, 0x1001);          /* duplicate opcode */
    cc(&l, 0x1001, 0);                      /* fills the first pending 0x1001 */
    cc(&l, 0x0c03, 0);
    cc(&l, 0x1001, 0x12);
    {
        uint8_t cs[6] = { 0x0f, 4, 0x0c, 1, 0x05, 0x04 };   /* Command Status for 0x0405, not sent */
        bcmbt_cmdlog_event(&l, cs, sizeof(cs));
    }
    CHECK(l.seq_n == 4);
    CHECK(bcmbt_cmdlog_seq_word(&l, 0) == (0x0c03u | 0x80000000u));
    CHECK(bcmbt_cmdlog_seq_word(&l, 1) == (0x1001u | 0x80000000u));
    CHECK(bcmbt_cmdlog_seq_word(&l, 2) == (0x100cu | (0x0cu << 16) | (1u << 24) | 0x80000000u));
    CHECK(bcmbt_cmdlog_seq_word(&l, 3) == (0x1001u | (0x12u << 16) | 0x80000000u));
    CHECK(bcmbt_cmdlog_seq_word(&l, 4) == 0);
    /* refused table: 20 distinct opcodes, one repeated */
    for (i = 0; i < 20; i++)
        bcmbt_cmdlog_refused(&l, (uint16_t)(0xfc00 + i));
    bcmbt_cmdlog_refused(&l, 0x100c);
    CHECK(l.refused_total == 22);
    CHECK(l.refused_last == 0x100c);
    CHECK(bcmbt_cmdlog_refused_word(&l, 0) == (0x100cu | (2u << 16)));
    CHECK(bcmbt_cmdlog_refused_word(&l, 1) == (0xfc00u | (1u << 16)));
    CHECK(bcmbt_cmdlog_refused_word(&l, 15) == (0xfc0eu | (1u << 16)));
    CHECK(bcmbt_cmdlog_refused_word(&l, 16) == 0);
    CHECK(l.refused_distinct >= 16);
    {   /* EXP2716 replay (bench: PolicyRefusedNN read 0 while the log showed refusals): 48
         * admitted start commands, then 2006, 2008, 200A, 200A, 0C1A refused -> the table
         * receipts must carry exactly what the sequence log carries */
        bcmbt_cmdlog e;
        unsigned k;
        static const uint16_t ref[5] = { 0x2006, 0x2008, 0x200a, 0x200a, 0x0c1a };
        bcmbt_cmdlog_init(&e);
        for (k = 0; k < 48; k++)
            bcmbt_cmdlog_sent(&e, 0x200b);
        for (k = 0; k < 5; k++)
            bcmbt_cmdlog_refused(&e, ref[k]);
        CHECK(e.seq_n == 53 && e.refused_total == 5 && e.refused_distinct == 4);
        CHECK(bcmbt_cmdlog_refused_word(&e, 0) == 0x00012006u);
        CHECK(bcmbt_cmdlog_refused_word(&e, 1) == 0x00012008u);
        CHECK(bcmbt_cmdlog_refused_word(&e, 2) == 0x0002200au);
        CHECK(bcmbt_cmdlog_refused_word(&e, 3) == 0x00010c1au);
        CHECK(bcmbt_cmdlog_refused_word(&e, 4) == 0);
        CHECK(bcmbt_cmdlog_seq_word(&e, 48) == (0x2006u | (0x0cu << 16) | (1u << 24) | 0x80000000u));
    }
    /* failure log so far: the 0x1001 status 0x12 (sequence index 3) and the unsent 0x0405
     * Command Status 0x0c (no index); refusals never enter it */
    CHECK(l.fail_total == 2);
    CHECK(bcmbt_cmdlog_fail_word(&l, 0) == (0x1001u | (0x12u << 16) | (3u << 24)));
    CHECK(bcmbt_cmdlog_fail_word(&l, 1) == (0x0405u | (0x0cu << 16) | (0xffu << 24)));
    CHECK(bcmbt_cmdlog_fail_word(&l, 2) == 0);
    /* sequence stops at 64 entries but keeps counting; positions 32..63 are recorded
     * (EXP2594: the BthMini 18 source lies among commands 32-55) */
    CHECK(l.seq_n == 25);   /* 4 + 21 refusals */
    for (i = 0; i < 40; i++)
        bcmbt_cmdlog_sent(&l, (uint16_t)(0x0c00 + i));
    CHECK(l.seq_n == 65 && bcmbt_cmdlog_seq_word(&l, 63) != 0 && bcmbt_cmdlog_seq_word(&l, 64) == 0);
    cc(&l, 0x0c0d, 0x02);                   /* index 25 + 13 = 38: inside 32..63 */
    CHECK(bcmbt_cmdlog_seq_word(&l, 38) == (0x0c0du | (0x02u << 16) | 0x80000000u));
    CHECK(bcmbt_cmdlog_fail_word(&l, 2) == (0x0c0du | (0x02u << 16) | (38u << 24)));
    cc(&l, 0x0c27, 0x01);                   /* index 64: beyond the sequence, still named */
    CHECK(bcmbt_cmdlog_fail_word(&l, 3) == (0x0c27u | (0x01u << 16) | (0xffu << 24)));
    cc(&l, 0x0c26, 0);                      /* status 0: not a failure */
    CHECK(l.fail_total == 4);
    for (i = 0; i < 20; i++)
        cc(&l, 0x2000, 0x11);
    CHECK(l.fail_total == 24 && bcmbt_cmdlog_fail_word(&l, 15) != 0 && bcmbt_cmdlog_fail_word(&l, 16) == 0);
    /* 0.0.15.0: tail of the last 16 commands (the 65th.. are visible), status filled */
    {
        bcmbt_cmdlog t;
        bcmbt_cmdlog_init(&t);
        CHECK(bcmbt_cmdlog_tail_word(&t, 0) == 0);
        for (i = 0; i < 89; i++)
            bcmbt_cmdlog_sent(&t, (uint16_t)(0x2000 + i));
        CHECK(t.seq_n == 89 && t.tail_n == 89);
        CHECK(bcmbt_cmdlog_seq_word(&t, 64) == 0);                       /* beyond the head log */
        CHECK((bcmbt_cmdlog_tail_word(&t, 0) & 0xffffu) == 0x2000u + 73u);   /* oldest of the tail */
        CHECK((bcmbt_cmdlog_tail_word(&t, 15) & 0xffffu) == 0x2000u + 88u);  /* newest */
        CHECK(bcmbt_cmdlog_tail_word(&t, 16) == 0);
        cc(&t, (uint16_t)(0x2000 + 80), 0x1f);
        CHECK(bcmbt_cmdlog_tail_word(&t, 7) == ((0x2000u + 80u) | (0x1fu << 16) | 0x80000000u));
        bcmbt_cmdlog_refused(&t, 0x2015);
        CHECK(bcmbt_cmdlog_tail_word(&t, 15) == (0x2015u | (0x0cu << 16) | (1u << 24) | 0x80000000u));
        /* short log: the tail starts at the first command */
        bcmbt_cmdlog_init(&t);
        bcmbt_cmdlog_sent(&t, 0x0c03);
        CHECK(bcmbt_cmdlog_tail_word(&t, 0) == (0x0c03u | (0xffu << 16) | 0x80000000u) && bcmbt_cmdlog_tail_word(&t, 1) == 0);
        /* disconnection reasons: first 8 distinct with counts */
        {
            uint8_t d[6] = { 0x05, 4, 0x00, 0x40, 0x00, 0x13 };
            bcmbt_cmdlog_event(&t, d, 6); bcmbt_cmdlog_event(&t, d, 6);
            d[5] = 0x08; bcmbt_cmdlog_event(&t, d, 6);
            for (i = 0; i < 10; i++) { d[5] = (uint8_t)(0x30 + i); bcmbt_cmdlog_event(&t, d, 6); }
            CHECK(t.disc_total == 13 && t.disc_distinct == 12);
            CHECK(bcmbt_cmdlog_disc_word(&t, 0) == (0x13u | (2u << 16)));
            CHECK(bcmbt_cmdlog_disc_word(&t, 1) == (0x08u | (1u << 16)));
            CHECK(bcmbt_cmdlog_disc_word(&t, 7) == (0x35u | (1u << 16)) && bcmbt_cmdlog_disc_word(&t, 8) == 0);
            d[1] = 5;                                  /* malformed: ignored */
            bcmbt_cmdlog_event(&t, d, 6);
            CHECK(t.disc_total == 13);
        }
        /* LE meta subevent histogram */
        {
            uint8_t m[5] = { 0x3e, 3, 0x01, 0, 0 };
            bcmbt_cmdlog_event(&t, m, 5);
            m[2] = 0x0a; bcmbt_cmdlog_event(&t, m, 5);
            m[2] = 0x22; bcmbt_cmdlog_event(&t, m, 5);
            CHECK(t.le_meta[1] == 1 && t.le_meta[10] == 1 && t.le_meta[15] == 1);
        }
        /* ACL by L2CAP channel: start fragments by CID, continuations, short */
        {
            uint8_t att[9] = { 0x40, 0x20, 5, 0, 1, 0, 0x04, 0x00, 0x0a };
            uint8_t smp[9] = { 0x40, 0x00, 5, 0, 1, 0, 0x06, 0x00, 0x01 };   /* PB 00 (host start) */
            uint8_t sig[9] = { 0x40, 0x20, 5, 0, 1, 0, 0x05, 0x00, 0x12 };
            uint8_t oth[9] = { 0x40, 0x20, 5, 0, 1, 0, 0x40, 0x00, 0x00 };
            uint8_t cont[6] = { 0x40, 0x10, 2, 0, 0xaa, 0xbb };
            bcmbt_cmdlog_acl(&t, 0, att, 9); bcmbt_cmdlog_acl(&t, 0, att, 9);
            bcmbt_cmdlog_acl(&t, 1, smp, 9); bcmbt_cmdlog_acl(&t, 0, smp, 9);
            bcmbt_cmdlog_acl(&t, 0, sig, 9); bcmbt_cmdlog_acl(&t, 0, oth, 9);
            bcmbt_cmdlog_acl(&t, 0, cont, 6); bcmbt_cmdlog_acl(&t, 0, att, 6);
            bcmbt_cmdlog_acl(&t, 0, NULL, 0);
            CHECK(t.acl_rx[0] == 2 && t.acl_rx[1] == 1 && t.acl_rx[2] == 1 && t.acl_rx[3] == 1);
            CHECK(t.acl_rx[4] == 1 && t.acl_rx[5] == 2 && t.acl_tx[2] == 1 && t.acl_tx[0] == 0);
        }
    }
    {   /* 0.0.20.0: HCI Hardware Error (0x10, code) and Data Buffer Overflow (0x1A, link
         * type): counted with the last value; malformed lengths ignored; nothing else moves */
        bcmbt_cmdlog h;
        static const uint8_t hw[3] = { 0x10, 1, 0x05 }, hw2[3] = { 0x10, 1, 0x42 },
                             ovf[3] = { 0x1a, 1, 0x01 }, hw_bad[4] = { 0x10, 2, 0, 0 },
                             ovf_short[2] = { 0x1a, 0 };
        bcmbt_cmdlog_init(&h);
        CHECK(h.hw_error == 0 && h.buf_overflow == 0);
        bcmbt_cmdlog_event(&h, hw, sizeof(hw));
        bcmbt_cmdlog_event(&h, hw2, sizeof(hw2));
        bcmbt_cmdlog_event(&h, ovf, sizeof(ovf));
        bcmbt_cmdlog_event(&h, hw_bad, sizeof(hw_bad));
        bcmbt_cmdlog_event(&h, ovf_short, sizeof(ovf_short));
        bcmbt_cmdlog_event(&h, hw, 2);
        CHECK(h.hw_error == 2 && h.hw_error_last == 0x42);
        CHECK(h.buf_overflow == 1 && h.buf_overflow_last == 0x01);
        CHECK(h.seq_n == 0 && h.fail_total == 0 && h.disc_total == 0);
    }
    {   /* next package (EXP2750 soak): failures other than the tier-4 advertising-cycle
         * pattern (0x200A answered 0x0C) are counted separately with the opcode, status and
         * absolute sequence number of the last one, for any run length */
        bcmbt_cmdlog f;
        unsigned k;
        bcmbt_cmdlog_init(&f);
        CHECK(f.fail_other == 0 && f.fail_other_seq == 0xffffffffu);
        for (k = 0; k < 100; k++) {             /* a long run: 100 failing enables */
            uint8_t cc[6] = { 0x0e, 4, 1, 0x0a, 0x20, 0x0c };
            bcmbt_cmdlog_sent(&f, 0x200a);
            bcmbt_cmdlog_event(&f, cc, sizeof(cc));
        }
        CHECK(f.fail_total == 100 && f.fail_other == 0);
        {   /* 0x200A with another status, and 0x2005 with 0x0C: both "other" */
            uint8_t a[6] = { 0x0e, 4, 1, 0x0a, 0x20, 0x12 }, b[6] = { 0x0e, 4, 1, 0x05, 0x20, 0x0c };
            bcmbt_cmdlog_sent(&f, 0x200a);     /* sequence number 100 */
            bcmbt_cmdlog_event(&f, a, sizeof(a));
            CHECK(f.fail_other == 1 && f.fail_other_op == 0x200a && f.fail_other_status == 0x12 &&
                  f.fail_other_seq == 100);
            bcmbt_cmdlog_sent(&f, 0x2001);     /* 101, answered later */
            bcmbt_cmdlog_sent(&f, 0x2005);     /* 102 */
            bcmbt_cmdlog_event(&f, b, sizeof(b));
            CHECK(f.fail_other == 2 && f.fail_other_op == 0x2005 && f.fail_other_status == 0x0c &&
                  f.fail_other_seq == 102);
        }
        {   /* a Command Status failure is classified the same way */
            uint8_t cs[6] = { 0x0f, 4, 0x01, 1, 0x0d, 0x20 };   /* 200D status 0x01 */
            bcmbt_cmdlog_sent(&f, 0x200d);     /* 103 */
            bcmbt_cmdlog_event(&f, cs, sizeof(cs));
            CHECK(f.fail_other == 3 && f.fail_other_op == 0x200d && f.fail_other_status == 0x01 &&
                  f.fail_other_seq == 103);
        }
        {   /* a failure whose command has left the 16-entry tail: counted, sequence unknown */
            uint8_t late[6] = { 0x0e, 4, 1, 0x03, 0x0c, 0x1f };
            bcmbt_cmdlog_sent(&f, 0x0c03);     /* 104 */
            for (k = 0; k < 20; k++)
                bcmbt_cmdlog_sent(&f, 0x1001);
            bcmbt_cmdlog_event(&f, late, sizeof(late));
            CHECK(f.fail_other == 4 && f.fail_other_op == 0x0c03 && f.fail_other_seq == 0xffffffffu);
        }
        CHECK(f.fail_total == 104);
        CHECK(bcmbt_cmdlog_fail_word(&f, 15) != 0 && bcmbt_cmdlog_fail_word(&f, 16) == 0);
        /* fail_index saturates: entries 0..15 are the first 16 failures; their indices are
         * sequence positions < 64 or 0xFF ("beyond the 64-entry log") - never a wrap */
        CHECK(f.fail_index[15] == 15);
    }
    printf("bcmbt_cmdlog: all tests passed\n");
    return 0;
}
