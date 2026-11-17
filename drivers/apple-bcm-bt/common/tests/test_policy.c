/* SPDX-License-Identifier: MIT */
/* Host test of bcmbt_policy.c - DEFAULT DENY.  Invariants:
 *  1. every opcode 0x0000..0xFFFF not on the allow-list is refused in RECEIVE_ONLY mode
 *     (whatever its parameters), with a spec-shaped Command Disallowed event;
 *  2. the whole vendor range 0xFC00..0xFFFF and every Link Control command except the two
 *     cancels are refused;
 *  3. conditional entries: Write_Scan_Enable only 0, LE scan enable only off or passive
 *     with the B6a yes; malformed commands are refused;
 *  3a. (0.0.7.0) the scan type is the one the controller confirmed with Command Complete
 *     status 0; a failed/refused parameter command keeps the previous type; with no
 *     confirmed type (start, after Reset) an enable is refused;
 *  4. OPEN mode passes everything (after the user's transmit yes). */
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

/* controller answer to a command: Command Complete with a status byte */
static void cc(bcmbt_policy *p, uint16_t op, uint8_t status)
{
    uint8_t e[6] = { 0x0e, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), status };
    bcmbt_policy_event(p, e, sizeof(e));
}

static const bcmbt_allow *find(uint16_t op)
{
    size_t n, i;
    const bcmbt_allow *a = bcmbt_policy_allow_list(&n);
    for (i = 0; i < n; i++)
        if (a[i].opcode == op)
            return &a[i];
    return NULL;
}

static void check_refusal(uint16_t op, const uint8_t *r, size_t rl)
{
    CHECK(rl == 6);
    if (bcmbt_policy_refusal_is_status(op)) {
        CHECK(r[0] == 0x0f && r[1] == 4 && r[2] == 0x0c && r[3] == 1);
        CHECK(r[4] == (uint8_t)op && r[5] == (uint8_t)(op >> 8));
    } else {
        CHECK(r[0] == 0x0e && r[1] == 4 && r[2] == 1);
        CHECK(r[3] == (uint8_t)op && r[4] == (uint8_t)(op >> 8) && r[5] == 0x0c);
    }
}

int main(void)
{
    bcmbt_policy p;
    uint8_t r[16], params[255];
    size_t rl, n, i;
    unsigned op;
    const bcmbt_allow *list = bcmbt_policy_allow_list(&n);
    static const uint8_t zero[1] = { 0 }, three[1] = { 3 }, one[1] = { 1 };
    static const uint8_t passive[7] = { 0, 0x10, 0, 0x10, 0, 0, 0 }, active[7] = { 1, 0x10, 0, 0x10, 0, 0, 0 };
    static const uint8_t en[2] = { 1, 0 }, dis[2] = { 0, 0 };
    static const uint8_t ext_p[8] = { 0, 0, 1, 0, 0x10, 0, 0x10, 0 };
    static const uint8_t ext_a[13] = { 0, 0, 5, 0, 0x10, 0, 0x10, 0, 1, 0x10, 0, 0x10, 0 };
    static const uint8_t xen[6] = { 1, 0, 0, 0, 0, 0 }, xdis[6] = { 0, 0, 0, 0, 0, 0 };

    memset(params, 0, sizeof(params));
    /* list sanity: unique, never vendor, never Link Control except the two cancels */
    for (i = 0; i < n; i++) {
        size_t j;
        for (j = i + 1; j < n; j++)
            CHECK(list[i].opcode != list[j].opcode);
        CHECK(list[i].opcode < 0xFC00);
        if ((list[i].opcode >> 10) == 0x01)
            CHECK(list[i].opcode == 0x0402 || list[i].opcode == 0x0404);
        CHECK((list[i].opcode >> 10) != 0x05 && (list[i].opcode >> 10) != 0x06);   /* Status, Testing */
        CHECK(list[i].sdk_name && list[i].sdk_name[0]);
    }

    /* 1+2: exhaustive default deny (unconditional entries pass with any length; the
     * others are covered below) */
    for (op = 0; op <= 0xFFFF; op++) {
        const bcmbt_allow *a = find((uint16_t)op);
        uint8_t plen;
        for (plen = 0; plen <= 7; plen = (uint8_t)(plen + 7)) {
            int rc;
            bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 0);
            rc = run(&p, (uint16_t)op, params, plen, r, &rl);
            if (!a) {
                CHECK(rc == 0);
                check_refusal((uint16_t)op, r, rl);
                CHECK(p.refused == 1);
            } else if (a->rule == BCMBT_ALLOW) {
                CHECK(rc == 1 && rl == 0);
            }
        }
    }
    /* known transmit commands, named by the review, are refused */
    {
        static const uint16_t tx[] = { 0x0401, 0x0403, 0x0405, 0x0409, 0x0419, 0x043D, 0x043F, 0x0441,
                                       0x0443, 0x200A, 0x200D, 0x2039, 0x2040, 0x2043, 0x2006, 0x2008,
                                       0xFC01, 0xFD97, 0xFE0D, 0xFFFF };
        for (i = 0; i < sizeof(tx) / sizeof(tx[0]); i++) {
            bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 1);
            CHECK(run(&p, tx[i], params, 5, r, &rl) == 0);
        }
        CHECK(bcmbt_policy_refusal_is_status(0x0401) && !bcmbt_policy_refusal_is_status(0x200A));
    }

    /* 3: conditional rules */
    bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 0);
    CHECK(run(&p, 0x0c1a, zero, 1, r, &rl) == 1);
    CHECK(run(&p, 0x0c1a, three, 1, r, &rl) == 0 && r[0] == 0x0e);
    CHECK(run(&p, 0x0c1a, one, 1, r, &rl) == 0);
    CHECK(run(&p, 0x200b, passive, 7, r, &rl) == 1);
    cc(&p, 0x200b, 0);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0);          /* no B6a yes: even passive refused */
    CHECK(run(&p, 0x200c, dis, 2, r, &rl) == 1);
    CHECK(run(&p, 0x2041, ext_p, 8, r, &rl) == 1);
    cc(&p, 0x2041, 0);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 0);
    CHECK(run(&p, 0x2042, xdis, 6, r, &rl) == 1);

    /* 3a: no confirmed type -> enable refused (default is not cited from a local source) */
    bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 1);  /* B6a yes */
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 0);
    CHECK(run(&p, 0x200c, dis, 2, r, &rl) == 1 && run(&p, 0x2042, xdis, 6, r, &rl) == 1);
    /* admitted but not yet confirmed: still refused */
    CHECK(run(&p, 0x200b, passive, 7, r, &rl) == 1);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0);
    cc(&p, 0x200b, 0);                                    /* controller confirms passive */
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
    /* active parameters admitted, controller fails them: the passive type stays */
    CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1);
    cc(&p, 0x200b, 0x12);
    CHECK(p.legacy_known && !p.legacy_active && p.legacy_pend_n == 0);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
    /* failure reported by Command Status also ends the pending command */
    CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1);
    {
        uint8_t cs[6] = { 0x0f, 4, 0x0c, 1, 0x0b, 0x20 };
        bcmbt_policy_event(&p, cs, sizeof(cs));
    }
    CHECK(p.legacy_pend_n == 0 && run(&p, 0x200c, en, 2, r, &rl) == 1);
    /* active parameters confirmed: refused */
    CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1);
    cc(&p, 0x200b, 0);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0);
    /* a refused (malformed) parameter command never reaches the chip: type unchanged */
    CHECK(run(&p, 0x200b, passive, 6, r, &rl) == 0);
    CHECK(p.legacy_pend_n == 0 && p.legacy_active);
    /* two outstanding (passive, active): the first success records the conservative OR */
    cc(&p, 0x200b, 0); /* stray completion with nothing pending: type becomes unknown */
    CHECK(!p.legacy_known);
    CHECK(run(&p, 0x200b, passive, 7, r, &rl) == 1 && run(&p, 0x200b, active, 7, r, &rl) == 1);
    cc(&p, 0x200b, 0);
    CHECK(p.legacy_known && p.legacy_active && run(&p, 0x200c, en, 2, r, &rl) == 0);
    cc(&p, 0x200b, 0);
    CHECK(p.legacy_pend_n == 0 && p.legacy_pend_active == 0);
    /* a Command Complete without a status byte confirms nothing */
    CHECK(run(&p, 0x200b, passive, 7, r, &rl) == 1);
    {
        uint8_t e5[5] = { 0x0e, 3, 1, 0x0b, 0x20 };
        bcmbt_policy_event(&p, e5, sizeof(e5));
    }
    CHECK(p.legacy_pend_n == 1 && p.legacy_active);
    cc(&p, 0x200b, 0);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
    /* Reset makes the type unknown again */
    CHECK(run(&p, 0x0c03, NULL, 0, r, &rl) == 1);
    CHECK(run(&p, 0x200c, en, 2, r, &rl) == 0);
    /* extended: same contract */
    CHECK(run(&p, 0x2041, ext_p, 8, r, &rl) == 1);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 0);
    cc(&p, 0x2041, 0);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 1);
    CHECK(run(&p, 0x2041, ext_a, 13, r, &rl) == 1);
    cc(&p, 0x2041, 0x11);                                 /* failed: passive stays */
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 1);
    CHECK(run(&p, 0x2041, ext_a, 13, r, &rl) == 1);
    cc(&p, 0x2041, 0);
    CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 0);
    CHECK(run(&p, 0x2041, ext_p, 7, r, &rl) == 0);        /* malformed parameters */
    CHECK(p.ext_pend_n == 0 && p.ext_active);
    /* legacy and extended types are separate */
    CHECK(!p.legacy_known);
    {
        uint8_t c[4] = { 0x03, 0x0c, 5, 0 };              /* Reset with a lying length */
        CHECK(bcmbt_policy_check(&p, c, 4, r, 16, &rl) == 0);
    }
    /* deterministic: the same command/answer sequence gives the same verdicts */
    {
        int v1[4], v2[4], k;
        for (k = 0; k < 2; k++) {
            int *v = k ? v2 : v1;
            bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 1);
            v[0] = run(&p, 0x200c, en, 2, r, &rl);
            run(&p, 0x200b, passive, 7, r, &rl); cc(&p, 0x200b, 0);
            v[1] = run(&p, 0x200c, en, 2, r, &rl);
            run(&p, 0x200b, active, 7, r, &rl); cc(&p, 0x200b, 3);
            v[2] = run(&p, 0x200c, en, 2, r, &rl);
            run(&p, 0x200b, active, 7, r, &rl); cc(&p, 0x200b, 0);
            v[3] = run(&p, 0x200c, en, 2, r, &rl);
        }
        CHECK(v1[0] == 0 && v1[1] == 1 && v1[2] == 1 && v1[3] == 0);
        CHECK(memcmp(v1, v2, sizeof(v1)) == 0);
    }

    /* 4: OPEN passes everything */
    bcmbt_policy_init(&p, BCMBT_POLICY_OPEN, 0);
    CHECK(run(&p, 0x0401, params, 5, r, &rl) == 1);
    CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 1);

    printf("bcmbt_policy: all tests passed (%zu allowed opcodes, default deny over 65536)\n", n);
    return 0;
}
