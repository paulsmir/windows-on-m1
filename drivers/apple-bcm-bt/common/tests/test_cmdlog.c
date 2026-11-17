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
    printf("bcmbt_cmdlog: all tests passed\n");
    return 0;
}
