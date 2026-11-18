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
 *  4. OPEN mode passes everything (after the user's transmit yes);
 *  5. (0.0.8.0) tiers DISCOVERY and PAIRING: exhaustive over 0x0000..0xFFFF, each tier
 *     passes exactly the union of its own and the lower tiers' entries; vendor range,
 *     advertising, inquiry scan, SCO/eSCO and test commands stay refused in every tier
 *     but OPEN; registry mapping. */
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
    return bcmbt_policy_check(p, c, 3u + plen, resp, BCMBT_POLICY_RESP_MAX, rl);
}

/* controller answer to a command: Command Complete with a status byte */
static void cc(bcmbt_policy *p, uint16_t op, uint8_t status)
{
    uint8_t e[6] = { 0x0e, 4, 1, (uint8_t)op, (uint8_t)(op >> 8), status };
    bcmbt_policy_event(p, e, sizeof(e));
}

static const bcmbt_allow *find_tier(bcmbt_policy_mode t, uint16_t op)
{
    size_t n, i;
    const bcmbt_allow *a = bcmbt_policy_tier_list(t, &n);
    for (i = 0; i < n; i++)
        if (a[i].opcode == op)
            return &a[i];
    return NULL;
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

/* Refusal shape (0.0.15.0): Command Status of 6 bytes, or Command Complete of 6 + the
 * opcode's return-parameter bytes, with the command's handle / address echoed after Status
 * (the exhaustive loops pass zero parameters, so the echo is zero there; test 10 checks it
 * with a pattern). */
static void check_refusal(uint16_t op, const uint8_t *r, size_t rl)
{
    uint8_t extra, echo;
    size_t i;
    if (bcmbt_policy_refusal_layout(op, &extra, &echo)) {
        CHECK(rl == 6);
        CHECK(r[0] == 0x0f && r[1] == 4 && r[2] == 0x0c && r[3] == 1);
        CHECK(r[4] == (uint8_t)op && r[5] == (uint8_t)(op >> 8));
    } else {
        CHECK(rl == 6u + extra && extra <= BCMBT_POLICY_RESP_MAX - 6u);
        CHECK(r[0] == 0x0e && r[1] == 4u + extra && r[2] == 1);
        CHECK(r[3] == (uint8_t)op && r[4] == (uint8_t)(op >> 8) && r[5] == 0x0c);
        for (i = 6; i < rl; i++)
            CHECK(r[i] == 0);
    }
}

/* ---- 0.0.11.0: pending-connection state table against a reference model ---- */
enum { SY_REQ_A_ACL, SY_REQ_A_SCO, SY_REQ_A_ESCO, SY_REQ_B_ACL, SY_REQ_B_SCO, SY_ACC_A, SY_ACC_B,
       SY_REJ_A, SY_REJ_B, SY_CC_A, SY_CC_B, SY_SCC_A, SY_SCC_B, SY_RESET, SY_D0EXIT, SY_N };
static const uint8_t ADDR[2][6] = { { 1, 2, 3, 4, 5, 6 }, { 6, 5, 4, 3, 2, 1 } };

static void ev_req(bcmbt_policy *p, int a, uint8_t type)
{
    uint8_t e[12] = { 0x04, 10 };
    memcpy(e + 2, ADDR[a], 6);
    e[11] = type;
    bcmbt_policy_event(p, e, 12);
}

static void ev_cc(bcmbt_policy *p, int a, int sync)
{
    uint8_t e[19];
    memset(e, 0, sizeof(e));
    e[0] = sync ? 0x2c : 0x03;
    e[1] = sync ? 17 : 11;
    memcpy(e + 5, ADDR[a], 6);
    bcmbt_policy_event(p, e, (size_t)e[1] + 2u);
}

static int cmd_addr(bcmbt_policy *p, uint16_t op, int a)
{
    uint8_t pr[7], r[BCMBT_POLICY_RESP_MAX];
    size_t rl;
    memcpy(pr, ADDR[a], 6);
    pr[6] = op == 0x040a ? 0x0f : 0x00;   /* Reject: reason; Accept: role */
    return run(p, op, pr, 7, r, &rl);
}

/* model: pending[a] = -1 none, else the newest request's Link_Type; Accept passes iff ACL */
static int step(bcmbt_policy *p, int pend[2], int sym)
{
    uint8_t r[BCMBT_POLICY_RESP_MAX];
    size_t rl;
    switch (sym) {
    case SY_REQ_A_ACL: ev_req(p, 0, 1); pend[0] = 1; return -1;
    case SY_REQ_A_SCO: ev_req(p, 0, 0); pend[0] = 0; return -1;
    case SY_REQ_A_ESCO: ev_req(p, 0, 2); pend[0] = 2; return -1;
    case SY_REQ_B_ACL: ev_req(p, 1, 1); pend[1] = 1; return -1;
    case SY_REQ_B_SCO: ev_req(p, 1, 0); pend[1] = 0; return -1;
    case SY_ACC_A: CHECK(cmd_addr(p, 0x0409, 0) == (pend[0] == 1)); return 0;
    case SY_ACC_B: CHECK(cmd_addr(p, 0x0409, 1) == (pend[1] == 1)); return 0;
    case SY_REJ_A: CHECK(cmd_addr(p, 0x040a, 0) == 1); pend[0] = -1; return -1;
    case SY_REJ_B: CHECK(cmd_addr(p, 0x040a, 1) == 1); pend[1] = -1; return -1;
    case SY_CC_A: ev_cc(p, 0, 0); pend[0] = -1; return -1;
    case SY_CC_B: ev_cc(p, 1, 0); pend[1] = -1; return -1;
    case SY_SCC_A: ev_cc(p, 0, 1); pend[0] = -1; return -1;
    case SY_SCC_B: ev_cc(p, 1, 1); pend[1] = -1; return -1;
    case SY_RESET: CHECK(run(p, 0x0c03, NULL, 0, r, &rl) == 1); pend[0] = pend[1] = -1; return -1;
    default: bcmbt_policy_power_reset(p); pend[0] = pend[1] = -1; return -1;
    }
}

static void conn_exhaustive(void)
{
    /* every sequence of 5 symbols over two addresses (15^5), each followed by an Accept
     * check for both addresses against the model */
    unsigned long seq, nseq = 1, steps = 0;
    int k;
    for (k = 0; k < 5; k++)
        nseq *= SY_N;
    for (seq = 0; seq < nseq; seq++) {
        bcmbt_policy p;
        int pend[2] = { -1, -1 };
        unsigned long v = seq;
        bcmbt_policy_init(&p, BCMBT_POLICY_PAIRING, 0);
        for (k = 0; k < 5; k++) {
            (void)step(&p, pend, (int)(v % SY_N));
            v /= SY_N;
            steps++;
        }
        (void)step(&p, pend, SY_ACC_A);
        (void)step(&p, pend, SY_ACC_B);
    }
    printf("bcmbt_policy: pending-connection table = model over %lu sequences (%lu steps)\n", nseq, steps);
}

/* Digest of every decision of one tier from the initial state: each opcode 0x0000..0xFFFF
 * with parameter lengths 0, 1 (values 0..3), 2, 6, 7, 8, 25 and a fixed pattern; FNV-1a
 * over (verdict, response length, response bytes) and the policy's refusal counter.  Pins
 * tiers 1-3 bit for bit across the tier-4 change (0.0.20.0).
 * LIMIT (review of 0.0.20.0): the fingerprint pins only the probed shapes - these ten
 * parameter lengths/values, the fixed pattern, and the initial policy state.  A change that
 * affects other lengths, other parameter bytes or a state reached only after earlier
 * commands (pending accept, confirmed scan type, credits) is not covered here; the
 * exhaustive and stateful tests elsewhere in this file cover those rules. */
static uint32_t tier_digest(bcmbt_policy_mode t)
{
    static const uint8_t lens[] = { 0, 1, 1, 1, 1, 2, 6, 7, 8, 25 };
    uint32_t h = 2166136261u;
    unsigned op, li, k;
    for (op = 0; op <= 0xFFFF; op++) {
        for (li = 0; li < sizeof(lens); li++) {
            bcmbt_policy q;
            uint8_t pr[32], r[BCMBT_POLICY_RESP_MAX];
            size_t rl = 0;
            int res;
            for (k = 0; k < sizeof(pr); k++)
                pr[k] = (uint8_t)(k * 37u + op);
            if (lens[li] == 1)
                pr[0] = (uint8_t)(li - 1u);   /* 0, 1, 2, 3 */
            bcmbt_policy_init(&q, t, 1);
            memset(r, 0, sizeof(r));
            res = run(&q, (uint16_t)op, pr, lens[li], r, &rl);
            h = (h ^ (uint32_t)(res + 3)) * 16777619u;
            h = (h ^ (uint32_t)rl) * 16777619u;
            for (k = 0; k < rl; k++)
                h = (h ^ r[k]) * 16777619u;
            h = (h ^ q.refused) * 16777619u;
        }
    }
    return h;
}

int main(void)
{
    if (getenv("POLICY_DIGEST")) {
        printf("digest t1=0x%08x t2=0x%08x t3=0x%08x\n", tier_digest(BCMBT_POLICY_RECEIVE_ONLY),
               tier_digest(BCMBT_POLICY_DISCOVERY), tier_digest(BCMBT_POLICY_PAIRING));
        return 0;
    }
    bcmbt_policy p;
    uint8_t r[BCMBT_POLICY_RESP_MAX], params[255];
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
        CHECK(bcmbt_policy_check(&p, c, 4, r, BCMBT_POLICY_RESP_MAX, &rl) == 0);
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

    /* 5: tiers */
    CHECK(bcmbt_policy_mode_from_reg(0) == BCMBT_POLICY_OPEN);
    CHECK(bcmbt_policy_mode_from_reg(1) == BCMBT_POLICY_RECEIVE_ONLY);
    CHECK(bcmbt_policy_mode_from_reg(2) == BCMBT_POLICY_DISCOVERY);
    CHECK(bcmbt_policy_mode_from_reg(3) == BCMBT_POLICY_PAIRING);
    CHECK(bcmbt_policy_mode_from_reg(4) == BCMBT_POLICY_HOST);
    CHECK(bcmbt_policy_mode_from_reg(5) == BCMBT_POLICY_RECEIVE_ONLY);
    CHECK(bcmbt_policy_mode_from_reg(0xffffffffu) == BCMBT_POLICY_RECEIVE_ONLY);
    {
        size_t nd, np, j;
        const bcmbt_allow *ld = bcmbt_policy_tier_list(BCMBT_POLICY_DISCOVERY, &nd);
        const bcmbt_allow *lp = bcmbt_policy_tier_list(BCMBT_POLICY_PAIRING, &np);
        CHECK(ld && nd > 0 && lp && np > 0);
        CHECK(bcmbt_policy_tier_list(BCMBT_POLICY_RECEIVE_ONLY, &j) == NULL && j == 0);
        CHECK(bcmbt_policy_tier_list(BCMBT_POLICY_OPEN, &j) == NULL && j == 0);
        /* tier entries: unconditional, unique, not in a lower tier, never vendor */
        for (i = 0; i < nd + np; i++) {
            const bcmbt_allow *e = i < nd ? &ld[i] : &lp[i - nd];
            CHECK((e->rule == BCMBT_ALLOW || (e->rule == BCMBT_ALLOW_ACCEPT_ACL && e->opcode == 0x0409)) &&
                  e->opcode < 0xFC00 && e->sdk_name && e->sdk_name[0]);
            CHECK(!find(e->opcode));
            if (i >= nd)
                CHECK(!find_tier(BCMBT_POLICY_DISCOVERY, e->opcode));
            for (j = i + 1; j < (i < nd ? nd : nd + np); j++)
                CHECK(e->opcode != (j < nd ? ld[j] : lp[j - nd]).opcode);
        }
    }
    {
        static const bcmbt_policy_mode tiers[2] = { BCMBT_POLICY_DISCOVERY, BCMBT_POLICY_PAIRING };
        /* never in a non-OPEN tier: advertising (legacy, extended, periodic), inquiry scan
         * via Write_Scan_Enable is a parameter rule (below), SCO/eSCO, sniff/hold/park,
         * test modes, Status/Testing groups, vendor */
        static const uint16_t never[] = { 0x2006, 0x2008, 0x2009, 0x200A, 0x2035, 0x2036, 0x2037,
                                          0x2038, 0x2039, 0x203E, 0x203F, 0x2040, 0x201D, 0x201E,
                                          0x201F, 0x2033, 0x2034, 0x0407, 0x0428, 0x0429, 0x043D,
                                          0x043E, 0x0441, 0x0443, 0x0403, 0x043F, 0x0801, 0x0805,
                                          0x0805, 0x1801, 0xFC01, 0xFD97, 0xFE0D, 0xFFFF };
        int t;
        for (t = 0; t < 2; t++) {
            bcmbt_policy_mode m = tiers[t];
            for (op = 0; op <= 0xFFFF; op++) {
                const bcmbt_allow *a = find((uint16_t)op);
                const bcmbt_allow *d = find_tier(BCMBT_POLICY_DISCOVERY, (uint16_t)op);
                const bcmbt_allow *q = find_tier(BCMBT_POLICY_PAIRING, (uint16_t)op);
                int expect = (a && a->rule == BCMBT_ALLOW) || (d && d->rule == BCMBT_ALLOW) ||
                             (m == BCMBT_POLICY_PAIRING && q && q->rule == BCMBT_ALLOW);
                int in_tier = a || d || (m == BCMBT_POLICY_PAIRING && q);
                int rc;
                bcmbt_policy_init(&p, m, 0);
                rc = run(&p, (uint16_t)op, params, 5, r, &rl);
                if (expect) {
                    CHECK(rc == 1 && rl == 0);
                } else if (!in_tier) {
                    CHECK(rc == 0);
                    check_refusal((uint16_t)op, r, rl);
                    CHECK(p.refused == 1);
                }
                if (op >= 0xFC00)
                    CHECK(rc == 0);
            }
            for (i = 0; i < sizeof(never) / sizeof(never[0]); i++) {
                bcmbt_policy_init(&p, m, 1);
                CHECK(run(&p, never[i], params, 5, r, &rl) == 0);
            }
            /* DISCOVERY: Inquiry passes; connections refused */
            bcmbt_policy_init(&p, m, 0);
            CHECK(run(&p, 0x0401, params, 5, r, &rl) == 1);
            CHECK(run(&p, 0x0405, params, 13, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(run(&p, 0x200d, params, 25, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(run(&p, 0x0419, params, 10, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(run(&p, 0x040b, params, 22, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            /* Write_Scan_Enable: 0 always, 2 (page scan) only PAIRING, 1/3 never */
            CHECK(run(&p, 0x0c1a, zero, 1, r, &rl) == 1);
            {
                static const uint8_t two[1] = { 2 };
                CHECK(run(&p, 0x0c1a, two, 1, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            }
            CHECK(run(&p, 0x0c1a, one, 1, r, &rl) == 0);
            CHECK(run(&p, 0x0c1a, three, 1, r, &rl) == 0);
            /* LE active scan allowed without the B6a flag, confirmed or not */
            CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
            CHECK(run(&p, 0x200b, active, 7, r, &rl) == 1);
            cc(&p, 0x200b, 0);
            CHECK(run(&p, 0x200c, en, 2, r, &rl) == 1);
            CHECK(run(&p, 0x2041, ext_a, 13, r, &rl) == 1);
            CHECK(run(&p, 0x2042, xen, 6, r, &rl) == 1);
            CHECK(run(&p, 0x2041, ext_p, 7, r, &rl) == 0);    /* malformed still refused */
            CHECK(run(&p, 0x200b, active, 6, r, &rl) == 0);
        }
        /* the same commands in RECEIVE_ONLY stay refused */
        bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 1);
        CHECK(run(&p, 0x0401, params, 5, r, &rl) == 0);
        CHECK(run(&p, 0x0405, params, 13, r, &rl) == 0);
        {
            static const uint8_t two[1] = { 2 };
            CHECK(run(&p, 0x0c1a, two, 1, r, &rl) == 0);
        }
    }

    /* 5b (0.0.20.0): tiers 1-3 bit for bit as before the HOST tier (digests computed on
     * b007e8c6e, the last commit before it), and HOST = PAIRING + allow_host + any
     * Write_Scan_Enable value 0-3, nothing else */
    {
        size_t nh, k, j;
        const bcmbt_allow *lh = bcmbt_policy_tier_list(BCMBT_POLICY_HOST, &nh);
        static const uint16_t still[] = {   /* refused at HOST too */
            0x1802, 0x1803, 0x1804, 0x201D, 0x201E, 0x201F, 0x2033, 0x2034, 0x204F, 0x2050,
            0x203E, 0x203F, 0x2040, 0x2044, 0x2045, 0x2046, 0x2047, 0x2048, 0x2049,
            0x2051, 0x2052, 0x2053, 0x2054, 0x2055, 0x2056, 0x2057, 0x2058, 0x2059,
            0x2060, 0x2061, 0x2062, 0x2063, 0x2064, 0x2065, 0x2066, 0x2067, 0x2068, 0x2069, 0x206A,
            0x0428, 0x0429, 0x043D, 0x043E, 0x0441, 0x0442, 0x0443, 0x0444,
            0x0C74, 0x0C75, 0x0C76, 0x0C77, 0x0C78, 0xFC00, 0xFC01, 0xFD97, 0xFFFF };
        static const uint16_t admitted[] = { 0x0C3A, 0x2006, 0x2008, 0x2009, 0x200A, 0x202B, 0x202C,
                                             0x2035, 0x2036, 0x2037, 0x2038, 0x2039 };
        CHECK(tier_digest(BCMBT_POLICY_RECEIVE_ONLY) == 0x1816c1c2u);
        CHECK(tier_digest(BCMBT_POLICY_DISCOVERY) == 0xc18e676cu);
        CHECK(tier_digest(BCMBT_POLICY_PAIRING) == 0x93827e70u);
        CHECK(lh && nh == sizeof(admitted) / sizeof(admitted[0]));
        for (k = 0; k < nh; k++) {
            CHECK(lh[k].rule == BCMBT_ALLOW && lh[k].opcode < 0xFC00 && lh[k].sdk_name && lh[k].sdk_name[0]);
            CHECK(lh[k].opcode == admitted[k]);
            CHECK(!find(lh[k].opcode) && !find_tier(BCMBT_POLICY_DISCOVERY, lh[k].opcode) &&
                  !find_tier(BCMBT_POLICY_PAIRING, lh[k].opcode));
            for (j = k + 1; j < nh; j++)
                CHECK(lh[k].opcode != lh[j].opcode);
        }
        /* exhaustive: HOST decides exactly as PAIRING except for allow_host and 0x0C1A */
        for (op = 0; op <= 0xFFFF; op++) {
            bcmbt_policy a3, a4;
            uint8_t r3[BCMBT_POLICY_RESP_MAX], r4[BCMBT_POLICY_RESP_MAX];
            size_t l3 = 0, l4 = 0;
            int c3, c4;
            if (op == 0x0C1A)
                continue;
            bcmbt_policy_init(&a3, BCMBT_POLICY_PAIRING, 0);
            bcmbt_policy_init(&a4, BCMBT_POLICY_HOST, 0);
            memset(r3, 0, sizeof(r3));
            memset(r4, 0, sizeof(r4));
            c3 = run(&a3, (uint16_t)op, params, 5, r3, &l3);
            c4 = run(&a4, (uint16_t)op, params, 5, r4, &l4);
            if (find_tier(BCMBT_POLICY_HOST, (uint16_t)op)) {
                CHECK(c3 == 0 && c4 == 1 && l4 == 0);
            } else {
                CHECK(c3 == c4 && l3 == l4 && memcmp(r3, r4, l3) == 0);
                if (c4 == 0)
                    check_refusal((uint16_t)op, r4, l4);
            }
        }
        for (k = 0; k < sizeof(still) / sizeof(still[0]); k++) {
            bcmbt_policy_init(&p, BCMBT_POLICY_HOST, 1);
            CHECK(run(&p, still[k], params, 5, r, &rl) == 0);
        }
        for (k = 0; k < 6; k++) {   /* Write_Scan_Enable at HOST: 0-3 pass, 4/5 and bad length refused */
            uint8_t v[1];
            v[0] = (uint8_t)k;
            bcmbt_policy_init(&p, BCMBT_POLICY_HOST, 0);
            CHECK(run(&p, 0x0c1a, v, 1, r, &rl) == (k <= 3 ? 1 : 0));
            CHECK(p.scan_en_req[k < 4 ? k : 0] == (k < 4 ? 1u : 0u));
        }
        bcmbt_policy_init(&p, BCMBT_POLICY_HOST, 0);
        CHECK(run(&p, 0x0c1a, params, 2, r, &rl) == 0);
        /* tier 3 still refuses 1/3 and the advertising set (the tier-3 behaviour of EXP2716) */
        bcmbt_policy_init(&p, BCMBT_POLICY_PAIRING, 0);
        CHECK(run(&p, 0x0c1a, three, 1, r, &rl) == 0 && run(&p, 0x200a, one, 1, r, &rl) == 0);
    }

    /* 6 (0.0.10.0, cross-review): credits, event filter auto-accept, SCO accept, stored keys,
     * keypress notification */
    {
        static const uint8_t f_clear[1] = { 0 }, f_all_no[3] = { 2, 0, 1 }, f_all_auto[3] = { 2, 0, 2 },
                             f_all_auto3[3] = { 2, 0, 3 }, f_addr_no[9] = { 2, 2, 1, 2, 3, 4, 5, 6, 1 },
                             f_addr_auto[9] = { 2, 2, 1, 2, 3, 4, 5, 6, 2 }, f_bad[4] = { 2, 0, 1, 0 },
                             f_inq[2] = { 1, 0 };
        static const uint8_t addr_a[7] = { 1, 2, 3, 4, 5, 6, 0 }, addr_b[7] = { 9, 9, 9, 9, 9, 9, 0 };
        uint8_t req[12] = { 0x04, 10, 1, 2, 3, 4, 5, 6, 0, 0, 0, 0x01 };
        static const bcmbt_policy_mode all[3] = { BCMBT_POLICY_RECEIVE_ONLY, BCMBT_POLICY_DISCOVERY,
                                                  BCMBT_POLICY_PAIRING };
        int t;
        /* credit: last controller ncmd minus commands admitted since; refusal echoes it */
        bcmbt_policy_init(&p, BCMBT_POLICY_RECEIVE_ONLY, 0);
        CHECK(bcmbt_policy_credit(&p) == 1);
        CHECK(run(&p, 0x1001, NULL, 0, r, &rl) == 1);             /* C1 outstanding */
        CHECK(bcmbt_policy_credit(&p) == 0);
        CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 0 && r[0] == 0x0e && r[2] == 0);   /* no credit given */
        cc(&p, 0x1001, 0);                                        /* controller: ncmd 1 */
        CHECK(bcmbt_policy_credit(&p) == 1);
        CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 0 && r[2] == 1);
        CHECK(run(&p, 0x0401, params, 5, r, &rl) == 0 && r[0] == 0x0f && r[3] == 1);
        {
            uint8_t e[6] = { 0x0e, 4, 5, 0, 0, 0 };              /* NOP with ncmd 5 */
            bcmbt_policy_event(&p, e, 6);
        }
        CHECK(bcmbt_policy_credit(&p) == 5);
        CHECK(run(&p, 0x1001, NULL, 0, r, &rl) == 1 && run(&p, 0x1002, NULL, 0, r, &rl) == 1);
        CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 0 && r[2] == 3);
        {
            uint8_t e[6] = { 0x0f, 4, 0, 0, 0x01, 0x04 };          /* Command Status ncmd 0 */
            bcmbt_policy_event(&p, e, 6);
        }
        CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 0 && r[2] == 0);
        for (t = 0; t < 3; t++) {
            bcmbt_policy_mode m = all[t];
            bcmbt_policy_init(&p, m, 0);
            /* Set_Event_Filter: no connection-setup auto-accept in any tier below OPEN */
            CHECK(run(&p, 0x0c05, f_clear, 1, r, &rl) == 1);
            CHECK(run(&p, 0x0c05, f_inq, 2, r, &rl) == 1);
            CHECK(run(&p, 0x0c05, f_all_no, 3, r, &rl) == 1);
            CHECK(run(&p, 0x0c05, f_addr_no, 9, r, &rl) == 1);
            CHECK(run(&p, 0x0c05, f_all_auto, 3, r, &rl) == 0);
            CHECK(run(&p, 0x0c05, f_all_auto3, 3, r, &rl) == 0);
            CHECK(run(&p, 0x0c05, f_addr_auto, 9, r, &rl) == 0);
            CHECK(run(&p, 0x0c05, f_bad, 4, r, &rl) == 0);
            CHECK(run(&p, 0x0c05, NULL, 0, r, &rl) == 0);
            /* stored keys and keypress: PAIRING only; Read Stored Link Key stays tier 1 */
            CHECK(run(&p, 0x0c11, params, 23, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(run(&p, 0x0c12, params, 7, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(run(&p, 0x0c60, params, 7, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            CHECK(r[0] == 0x0e || m == BCMBT_POLICY_PAIRING);    /* Command Complete refusal */
            CHECK(run(&p, 0x0c0d, params, 7, r, &rl) == 1);
            /* Accept_Connection_Request: PAIRING, and only for a remembered ACL request */
            CHECK(run(&p, 0x0409, addr_a, 7, r, &rl) == 0);          /* nothing requested */
            req[11] = 0x01;
            bcmbt_policy_event(&p, req, 12);
            CHECK(run(&p, 0x0409, addr_b, 7, r, &rl) == 0);          /* other address */
            CHECK(run(&p, 0x0409, addr_a, 6, r, &rl) == 0);          /* malformed */
            CHECK(run(&p, 0x0409, addr_a, 7, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
            if (m == BCMBT_POLICY_PAIRING)
                CHECK(run(&p, 0x0409, addr_a, 7, r, &rl) == 1);      /* 0.0.11.0: kept until the outcome */
            req[11] = 0x00;                                          /* SCO request */
            bcmbt_policy_event(&p, req, 12);
            CHECK(run(&p, 0x0409, addr_a, 7, r, &rl) == 0);
            req[11] = 0x02;                                          /* eSCO request */
            bcmbt_policy_event(&p, req, 12);
            CHECK(run(&p, 0x0409, addr_a, 7, r, &rl) == 0);
            /* Reject stays allowed for any request in PAIRING */
            CHECK(run(&p, 0x040a, addr_a, 7, r, &rl) == (m == BCMBT_POLICY_PAIRING ? 1 : 0));
        }
        /* table wraps: the 5th request evicts the oldest */
        bcmbt_policy_init(&p, BCMBT_POLICY_PAIRING, 0);
        for (t = 0; t < 5; t++) {
            req[2] = (uint8_t)(0x10 + t); req[11] = 0x01;
            bcmbt_policy_event(&p, req, 12);
        }
        {
            uint8_t a0[7] = { 0x10, 2, 3, 4, 5, 6, 0 }, a4[7] = { 0x14, 2, 3, 4, 5, 6, 0 };
            CHECK(run(&p, 0x0409, a0, 7, r, &rl) == 0 && run(&p, 0x0409, a4, 7, r, &rl) == 1);
        }
        bcmbt_policy_init(&p, BCMBT_POLICY_OPEN, 0);
        CHECK(run(&p, 0x0c05, f_all_auto, 3, r, &rl) == 1 && run(&p, 0x0409, addr_b, 7, r, &rl) == 1);
    }

    /* 7 (0.0.11.0, re-review): RED sequences, model, overflow, credit undo */
    {
        bcmbt_policy q;
        int pend[2] = { -1, -1 };
        /* X: ACL request -> stack rejects -> SCO request -> Accept must be refused */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        step(&q, pend, SY_REQ_A_ACL); step(&q, pend, SY_REJ_A); step(&q, pend, SY_REQ_A_SCO);
        CHECK(cmd_addr(&q, 0x0409, 0) == 0);
        /* X: ACL request -> accept timeout (Connection Complete) -> SCO request -> refused */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        ev_req(&q, 0, 1); ev_cc(&q, 0, 0); ev_req(&q, 0, 0);
        CHECK(cmd_addr(&q, 0x0409, 0) == 0);
        /* X: SCO request (stale) -> ACL request -> the legitimate ACL Accept passes */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        ev_req(&q, 0, 0); ev_req(&q, 0, 1);
        CHECK(cmd_addr(&q, 0x0409, 0) == 1);
        /* overflow: 5 distinct peers, the oldest is evicted (refused), the others pass */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        {
            uint8_t e[12] = { 0x04, 10, 0, 2, 3, 4, 5, 6, 0, 0, 0, 1 }, pr[7] = { 0, 2, 3, 4, 5, 6, 0 };
            int k;
            for (k = 0; k < 5; k++) {
                e[2] = (uint8_t)(0x20 + k);
                bcmbt_policy_event(&q, e, 12);
            }
            for (k = 0; k < 5; k++) {
                pr[0] = (uint8_t)(0x20 + k);
                CHECK(run(&q, 0x0409, pr, 7, r, &rl) == (k == 0 ? 0 : 1));
            }
            /* re-request from an existing address does not evict anyone */
            e[2] = 0x22;
            bcmbt_policy_event(&q, e, 12);
            for (k = 1; k < 5; k++) {
                pr[0] = (uint8_t)(0x20 + k);
                CHECK(run(&q, 0x0409, pr, 7, r, &rl) == 1);
            }
        }
        /* malformed completes are ignored (entry stays) */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        ev_req(&q, 0, 1);
        {
            uint8_t e[12] = { 0x03, 10 };
            memcpy(e + 4, ADDR[0], 6);
            bcmbt_policy_event(&q, e, 12);
        }
        CHECK(cmd_addr(&q, 0x0409, 0) == 1);
        conn_exhaustive();

        /* credit: an admitted command whose send failed gives its credit back */
        bcmbt_policy_init(&q, BCMBT_POLICY_RECEIVE_ONLY, 0);
        {
            uint32_t ep;
            CHECK(run(&q, 0x1001, NULL, 0, r, &rl) == 1);
            ep = bcmbt_policy_credit_epoch(&q);
            CHECK(bcmbt_policy_credit(&q) == 0);
            bcmbt_policy_send_failed(&q, ep);
            CHECK(bcmbt_policy_credit(&q) == 1);
            CHECK(run(&q, 0xFC01, params, 6, r, &rl) == 0 && r[2] == 1);   /* no stall */
            /* a credit event between admit and failure: no undo (the event excluded it) */
            CHECK(run(&q, 0x1001, NULL, 0, r, &rl) == 1);
            ep = bcmbt_policy_credit_epoch(&q);
            cc(&q, 0x1002, 0);                         /* ncmd 1, sent_since 0 */
            CHECK(run(&q, 0x1003, NULL, 0, r, &rl) == 1);   /* admitted after the event */
            bcmbt_policy_send_failed(&q, ep);
            CHECK(bcmbt_policy_credit(&q) == 0);       /* 0x1003 still counted */
            /* power reset: credit 1, table empty */
            ev_req(&q, 0, 1);
            bcmbt_policy_power_reset(&q);
            CHECK(bcmbt_policy_credit(&q) == 1 && !bcmbt_conn_accept_ok(&q.conn, ADDR[0]));
        }
    }

    /* 8 (0.0.12.0, B7 walk-through): refusal event types, 0x0C35, scan-enable histogram */
    {
        bcmbt_policy q;
        static const uint8_t two[1] = { 2 };
        /* Command Status only for commands that complete with a later event */
        static const uint16_t is_st[] = { 0x0401, 0x0405, 0x0406, 0x0409, 0x040a, 0x0411, 0x0413, 0x0419,
                                          0x041b, 0x0428, 0x043d, 0x0803, 0x0804, 0x0807, 0x080b, 0x200d,
                                          0x2019, 0x2025, 0x2026, 0x2043, 0x0831, 0x0832 };
        static const uint16_t is_cc[] = { 0x0402, 0x0408, 0x040b, 0x040c, 0x041a, 0x042b, 0x042c, 0x0809,
                                          0x080d, 0x0811, 0x0c1a, 0x0c28, 0x0c37, 0x1405, 0x1408, 0x2006,
                                          0x200a, 0x200c, 0x2022, 0xfc01 };
        for (i = 0; i < sizeof(is_st) / sizeof(is_st[0]); i++)
            CHECK(bcmbt_policy_refusal_is_status(is_st[i]));
        for (i = 0; i < sizeof(is_cc) / sizeof(is_cc[0]); i++)
            CHECK(!bcmbt_policy_refusal_is_status(is_cc[i]));
        /* tier 3 refuses Sniff Mode with a Command Status, Write LSTO with a Command Complete */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        /* (0.0.14.0: Sniff Mode and Write LSTO are admitted at tier 3; Hold Mode / Read RSSI
         * keep the two refusal shapes) */
        CHECK(run(&q, 0x0801, params, 6, r, &rl) == 0 && r[0] == 0x0f && r[2] == 0x0c);
        CHECK(run(&q, 0x1406, params, 2, r, &rl) == 0 && r[0] == 0x0e && r[5] == 0x0c);   /* 0.0.15.0: 1405 admitted */
        /* Host_Number_Of_Completed_Packets: tier 3 only, and it holds no command credit */
        CHECK(bcmbt_policy_credit(&q) == 1);
        CHECK(run(&q, 0x0c35, params, 5, r, &rl) == 1 && bcmbt_policy_credit(&q) == 1);
        CHECK(run(&q, 0x1001, NULL, 0, r, &rl) == 1 && bcmbt_policy_credit(&q) == 0);
        bcmbt_policy_init(&q, BCMBT_POLICY_DISCOVERY, 0);
        CHECK(run(&q, 0x0c35, params, 5, r, &rl) == 0);
        /* Write_Scan_Enable requests by value, admitted or refused */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        run(&q, 0x0c1a, zero, 1, r, &rl); run(&q, 0x0c1a, two, 1, r, &rl);
        run(&q, 0x0c1a, three, 1, r, &rl); run(&q, 0x0c1a, three, 1, r, &rl);
        CHECK(q.scan_en_req[0] == 1 && q.scan_en_req[1] == 0 && q.scan_en_req[2] == 1 && q.scan_en_req[3] == 2);
    }

    /* 9 (0.0.14.0, B7-mouse): link maintenance in tier 3 only; reconnection/PHY receipts */
    {
        bcmbt_policy q;
        static const uint16_t maint[] = { 0x0803, 0x0804, 0x0811, 0x080b, 0x0c27, 0x0c28, 0x0c36, 0x0c37 };
        static const bcmbt_policy_mode lower[2] = { BCMBT_POLICY_RECEIVE_ONLY, BCMBT_POLICY_DISCOVERY };
        int t;
        for (i = 0; i < sizeof(maint) / sizeof(maint[0]); i++) {
            for (t = 0; t < 2; t++) {
                bcmbt_policy_init(&q, lower[t], 1);
                CHECK(run(&q, maint[i], params, 10, r, &rl) == 0);
            }
            bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
            CHECK(run(&q, maint[i], params, 10, r, &rl) == 1);
        }
        /* events: requests by type, completes, LE completes, ext reports, mode changes */
        bcmbt_policy_init(&q, BCMBT_POLICY_PAIRING, 0);
        ev_req(&q, 0, 1); ev_req(&q, 1, 0); ev_req(&q, 0, 2);
        CHECK(q.diag.conn_req[1] == 1 && q.diag.conn_req[0] == 1 && q.diag.conn_req[2] == 1);
        CHECK(cmd_addr(&q, 0x0409, 0) == 0 && q.diag.accept_admitted == 0);   /* eSCO newest */
        ev_req(&q, 0, 1);
        CHECK(cmd_addr(&q, 0x0409, 0) == 1 && q.diag.accept_admitted == 1);
        ev_cc(&q, 0, 0);                                    /* status 0 */
        CHECK(q.diag.conn_complete_ok == 1);
        {
            uint8_t e[13] = { 0x03, 11, 0x08 };             /* failed (timeout): not counted */
            bcmbt_policy_event(&q, e, 13);
            CHECK(q.diag.conn_complete_ok == 1);
        }
        {
            uint8_t le[21] = { 0x3e, 19, 0x01, 0x00 }, lef[21] = { 0x3e, 19, 0x01, 0x3e };
            uint8_t enh[33] = { 0x3e, 31, 0x0a, 0x00 }, xr[12] = { 0x3e, 10, 0x0d, 1 };
            uint8_t mc[8] = { 0x14, 6, 0, 1, 0, 2, 0x20, 0 };
            bcmbt_policy_event(&q, le, 21); bcmbt_policy_event(&q, lef, 21);
            bcmbt_policy_event(&q, enh, 33); bcmbt_policy_event(&q, xr, 12);
            bcmbt_policy_event(&q, mc, 8);
            mc[5] = 0; bcmbt_policy_event(&q, mc, 8);
            CHECK(q.diag.le_conn_complete_ok == 2 && q.diag.le_ext_adv_reports == 1);
            CHECK(q.diag.mode_change[2] == 1 && q.diag.mode_change[0] == 1);
        }
        /* coded PHY asked: 2041 bit 2 of Scanning_PHYs, 2043 Initiating_PHYs, 2031, 2032 */
        {
            uint8_t x1[8] = { 0, 0, 0x01, 0, 0x10, 0, 0x10, 0 }, x5[13] = { 0, 0, 0x05, 0, 0x10, 0, 0x10, 0, 0, 0x10, 0, 0x10, 0 };
            uint8_t c43[26], d31[3] = { 0, 0x03, 0x03 }, d31c[3] = { 0, 0x07, 0x03 }, s32[7] = { 1, 0, 0, 0x02, 0x04, 0, 0 };
            memset(c43, 0, sizeof(c43));
            c43[9] = 0x01;
            CHECK(run(&q, 0x2041, x1, 8, r, &rl) == 1 && q.diag.le_coded_asked == 0 && q.diag.le_ext_cmds == 1);
            CHECK(run(&q, 0x2041, x5, 13, r, &rl) == 1 && q.diag.le_coded_asked == 1);
            CHECK(run(&q, 0x2043, c43, 26, r, &rl) == 1 && q.diag.le_coded_asked == 1);
            c43[9] = 0x05;
            CHECK(run(&q, 0x2043, c43, 26, r, &rl) == 1 && q.diag.le_coded_asked == 2 && q.diag.le_ext_cmds == 4);
            CHECK(run(&q, 0x2031, d31, 3, r, &rl) == 1 && q.diag.le_coded_asked == 2);
            CHECK(run(&q, 0x2031, d31c, 3, r, &rl) == 1 && q.diag.le_coded_asked == 3);
            CHECK(run(&q, 0x2032, s32, 7, r, &rl) == 1 && q.diag.le_coded_asked == 4);
        }
    }

    /* 10 (0.0.15.0, EXP2664): the pure link reads are tier 3 only; every refusal of a
     * Command-Complete-class opcode has the full return length with the command's handle or
     * address echoed - checked over the whole refusal set of every tier */
    {
        bcmbt_policy q;
        static const uint16_t reads[] = { 0x2015, 0x1405, 0x1403, 0x0c2d };
        static const bcmbt_policy_mode all4[3] = { BCMBT_POLICY_RECEIVE_ONLY, BCMBT_POLICY_DISCOVERY,
                                                   BCMBT_POLICY_PAIRING };
        uint8_t pat[255];
        unsigned long nref = 0, nlong = 0;
        int t;
        for (i = 0; i < sizeof(pat); i++)
            pat[i] = (uint8_t)(0xA0u + i);
        for (i = 0; i < sizeof(reads) / sizeof(reads[0]); i++) {
            for (t = 0; t < 3; t++) {
                bcmbt_policy_init(&q, all4[t], 1);
                CHECK(run(&q, reads[i], pat, 2, r, &rl) == (all4[t] == BCMBT_POLICY_PAIRING ? 1 : 0));
            }
        }
        /* EXP2664 case at tier 1/2: LE Read Channel Map refused as 13 bytes, handle echoed */
        bcmbt_policy_init(&q, BCMBT_POLICY_DISCOVERY, 0);
        CHECK(run(&q, 0x2015, pat, 2, r, &rl) == 0 && rl == 13);
        CHECK(r[0] == 0x0e && r[1] == 11 && r[3] == 0x15 && r[4] == 0x20 && r[5] == 0x0c);
        CHECK(r[6] == pat[0] && r[7] == pat[1]);
        for (i = 8; i < 13; i++)
            CHECK(r[i] == 0);
        /* status-only where the opcode returns only Status */
        CHECK(run(&q, 0x200a, pat, 1, r, &rl) == 0 && rl == 6 && r[1] == 4);
        {   /* 0.0.16.0: the refusal-layout gap walk (run sheet after 0.0.15.0), Core spec as
             * recalled, UNVERIFIED; 1409/140A/140C stay status-only (variable length) */
            static const struct { uint16_t op; uint8_t extra, echo; } gap[] = {
                { 0x0441, 3, BCMBT_ECHO_NONE }, { 0x0442, 7, BCMBT_ECHO_BDADDR },
                { 0x0C21, 1, BCMBT_ECHO_NONE }, { 0x0C29, 1, BCMBT_ECHO_NONE },
                { 0x0C2B, 1, BCMBT_ECHO_NONE }, { 0x0C2E, 1, BCMBT_ECHO_NONE },
                { 0x0C3B, 1, BCMBT_ECHO_NONE }, { 0x0C3D, 1, BCMBT_ECHO_NONE },
                { 0x0C48, 1, BCMBT_ECHO_NONE }, { 0x0C61, 2, BCMBT_ECHO_NONE },
                { 0x0C64, 5, BCMBT_ECHO_NONE }, { 0x0C66, 1, BCMBT_ECHO_NONE },
                { 0x0C68, 5, BCMBT_ECHO_HANDLE }, { 0x0C69, 4, BCMBT_ECHO_NONE },
                { 0x0C74, 1, BCMBT_ECHO_NONE }, { 0x0C75, 1, BCMBT_ECHO_NONE },
                { 0x0C76, 1, BCMBT_ECHO_NONE }, { 0x0C77, 7, BCMBT_ECHO_NONE },
                { 0x0C78, 2, BCMBT_ECHO_NONE }, { 0x0C7B, 4, BCMBT_ECHO_HANDLE },
                { 0x0C7C, 2, BCMBT_ECHO_HANDLE }, { 0x0C7E, 2, BCMBT_ECHO_NONE },
                { 0x0C80, 2, BCMBT_ECHO_NONE }, { 0x140B, 1, BCMBT_ECHO_NONE },
                { 0x1801, 1, BCMBT_ECHO_NONE }, { 0x201F, 2, BCMBT_ECHO_NONE },
                { 0x202B, 6, BCMBT_ECHO_NONE }, { 0x202C, 6, BCMBT_ECHO_NONE },
                { 0x203A, 2, BCMBT_ECHO_NONE }, { 0x203B, 1, BCMBT_ECHO_NONE },
                { 0x1409, 0, BCMBT_ECHO_NONE }, { 0x140A, 0, BCMBT_ECHO_NONE },
                { 0x140C, 0, BCMBT_ECHO_NONE },
            };
            uint8_t extra, echo;
            for (i = 0; i < sizeof(gap) / sizeof(gap[0]); i++) {
                CHECK(bcmbt_policy_refusal_layout(gap[i].op, &extra, &echo) == 0);
                CHECK(extra == gap[i].extra && echo == gap[i].echo);
            }
            /* 202B is refused with the address type + identity address as parameters: the
             * returned RPA is zeros, never the command's identity address */
            {
                static const uint8_t id7[7] = { 1, 0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6 };
                CHECK(run(&q, 0x202b, id7, 7, r, &rl) == 0 && rl == 12);
                for (i = 6; i < 12; i++)
                    CHECK(r[i] == 0);
            }
            /* malformed 203A at tier 1 (length byte disagrees with the packet): full length */
            {
                static const uint8_t bad[4] = { 0x3a, 0x20, 0x05, 0x00 };
                bcmbt_policy_init(&q, BCMBT_POLICY_RECEIVE_ONLY, 0);
                CHECK(bcmbt_policy_check(&q, bad, sizeof(bad), r, sizeof(r), &rl) == 0);
                CHECK(rl == 8 && r[1] == 6 && r[5] == 0x0c && r[6] == 0 && r[7] == 0);
            }
            bcmbt_policy_init(&q, BCMBT_POLICY_DISCOVERY, 0);
        }
        /* every refused opcode of every tier, with a parameter pattern */
        for (t = 0; t < 3; t++) {
            for (op = 0; op <= 0xFFFF; op++) {
                uint8_t extra, echo, plen;
                size_t k, n;
                bcmbt_policy_init(&q, all4[t], 0);
                for (plen = 0; plen <= 8; plen = (uint8_t)(plen + 8)) {
                    if (run(&q, (uint16_t)op, pat, plen, r, &rl) != 0)
                        continue;
                    nref++;
                    if (bcmbt_policy_refusal_layout((uint16_t)op, &extra, &echo)) {
                        CHECK(rl == 6 && r[0] == 0x0f);
                        continue;
                    }
                    CHECK(rl == 6u + extra && r[0] == 0x0e && r[1] == 4u + extra && r[5] == 0x0c);
                    n = echo == BCMBT_ECHO_HANDLE ? 2u : echo == BCMBT_ECHO_BDADDR ? 6u : 0u;
                    CHECK(n <= extra);
                    for (k = 0; k < extra; k++)
                        CHECK(r[6 + k] == ((k < n && plen >= n) ? pat[k] : 0));
                    if (extra)
                        nlong++;
                }
            }
        }
        printf("bcmbt_policy: %lu refusals checked for shape (%lu with return parameters)\n", nref, nlong);
    }

    /* 4: OPEN passes everything */
    bcmbt_policy_init(&p, BCMBT_POLICY_OPEN, 0);
    CHECK(run(&p, 0x0401, params, 5, r, &rl) == 1);
    CHECK(run(&p, 0xFC01, params, 6, r, &rl) == 1);

    {
        size_t nd, np;
        (void)bcmbt_policy_tier_list(BCMBT_POLICY_DISCOVERY, &nd);
        (void)bcmbt_policy_tier_list(BCMBT_POLICY_PAIRING, &np);
        size_t nh;
        (void)bcmbt_policy_tier_list(BCMBT_POLICY_HOST, &nh);
        printf("bcmbt_policy: all tests passed (%zu allowed opcodes, +%zu discovery, +%zu pairing, +%zu host; "
               "default deny over 65536 per tier; tiers 1-3 pinned by digest)\n", n, nd, np, nh);
    }
    return 0;
}
