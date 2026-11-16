/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_policy.c: in RECEIVE_ONLY mode nothing that transmits reaches the
 * chip, everything else passes untouched, refusals carry the spec-shaped response. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../bcmbt_policy.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static int run(bcmbt_policy *p, uint16_t op, const uint8_t *pr, uint8_t plen, uint8_t *resp, size_t *rl)
{
    uint8_t c[260];
    c[0] = (uint8_t)op; c[1] = (uint8_t)(op >> 8); c[2] = plen;
    if (plen)
        memcpy(c + 3, pr, plen);
    return bcmbt_policy_check(p, c, 3u + plen, resp, 16, rl);
}

int main(void)
{
    bcmbt_policy p;
    uint8_t r[16];
    size_t rl;
    static const uint8_t inq[5] = { 0x33, 0x8b, 0x9e, 8, 0 };
    static const uint8_t one[1] = { 1 }, zero[1] = { 0 }, three[1] = { 3 };
    static const uint8_t passive[7] = { 0, 0x10, 0, 0x10, 0, 0, 0 }, active[7] = { 1, 0x10, 0, 0x10, 0, 0, 0 };
    static const uint8_t en[2] = { 1, 0 }, dis[2] = { 0, 0 };
    static const uint8_t ext_p[8] = { 0, 0, 1, 0, 0x10, 0, 0x10, 0 };          /* 1M passive */
    static const uint8_t ext_a[13] = { 0, 0, 5, 0, 0x10, 0, 0x10, 0, 1, 0x10, 0, 0x10, 0 }; /* 1M passive, coded active */
    static const uint8_t ext_bad[7] = { 0, 0, 1, 0, 0x10, 0, 0x10 };
    static const uint8_t xen[6] = { 1, 0, 0, 0, 0, 0 };

    /* OPEN: everything passes, scan state still tracked */
    bcmbt_policy_init(&p, BCMBT_POLICY_OPEN);
    CHECK(run(&p, 0x0401, inq, 5, r, &rl) == 1 && rl == 0);
    CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1 && p.legacy_scan_active == 1);

    bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY);
    /* stack initialisation commands pass */
    CHECK(run(&p, 0x0c03, NULL, 0, r, &rl) == 1);              /* Reset */
    CHECK(run(&p, 0x1001, NULL, 0, r, &rl) == 1);              /* Read Local Version */
    CHECK(run(&p, 0x0c01, (const uint8_t *)"\xff\xff\xff\xff\xff\xff\xff\x3f", 8, r, &rl) == 1); /* Set Event Mask */
    CHECK(run(&p, 0x0c1a, zero, 1, r, &rl) == 1);              /* scans off: allowed */
    CHECK(run(&p, 0x200a, zero, 1, r, &rl) == 1);              /* advertising off: allowed */
    /* Inquiry -> Command Status, Disallowed */
    CHECK(run(&p, 0x0401, inq, 5, r, &rl) == 0 && rl == 6);
    CHECK(r[0] == 0x0f && r[1] == 4 && r[2] == 0x0c && r[3] == 1 && r[4] == 0x01 && r[5] == 0x04);
    /* Write Scan Enable (page scan) -> Command Complete, Disallowed */
    CHECK(run(&p, 0x0c1a, three, 1, r, &rl) == 0);
    CHECK(r[0] == 0x0e && r[1] == 4 && r[2] == 1 && r[3] == 0x1a && r[4] == 0x0c && r[5] == 0x0c);
    CHECK(run(&p, 0x200a, one, 1, r, &rl) == 0);
    CHECK(run(&p, 0x200d, (const uint8_t *)"0123456789abcdefghijklmn", 25 - 0, r, &rl) == 0 && r[0] == 0x0f);
    CHECK(run(&p, 0x2043, (const uint8_t *)"0123456789", 10, r, &rl) == 0 && r[0] == 0x0f);
    /* LE scan: passive allowed, active refused, disable always allowed */
    CHECK(run(&p, 0x200b, passive, 7, r, &rl) == 1);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
    CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1);            /* parameters alone do not transmit */
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0 && r[0] == 0x0e);
    CHECK(run(&p, 0x200c, dis, 2, r, &rl) == 1);
    /* extended scanning: any active PHY refuses the enable; malformed params refused */
    CHECK(run(&p, 0x2041, ext_p, 8, r, &rl) == 1);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 1);
    CHECK(run(&p, 0x2041, ext_a, 13, r, &rl) == 1 && p.ext_scan_active == 1);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 0);
    CHECK(run(&p, 0x2041, ext_bad, 7, r, &rl) == 0);
    /* malformed command (length byte lies) is refused, not passed */
    {
        uint8_t c[4] = { 0x01, 0x04, 5, 0 };
        CHECK(bcmbt_policy_check(&p, c, 4, r, 16, &rl) == 0 && r[0] == 0x0e);
    }
    CHECK(p.refused == 9);   /* inquiry, scan enable, adv, 2 create conn, 2 scan enable, ext params, malformed */
    printf("bcmbt_policy: all tests passed\n");
    return 0;
}
