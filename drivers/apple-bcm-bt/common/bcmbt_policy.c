/* SPDX-License-Identifier: MIT */
/* See bcmbt_policy.h.  Opcodes from the Bluetooth Core specification Vol 4 Part E §7, as
 * recalled: verify against Core 5.4 before this filter is wired into the driver
 * (BT1_DESIGN.md NOT VERIFIED). */
#include "bcmbt_policy.h"

#include <string.h>

enum { R_NONE = 0, R_STATUS, R_COMPLETE };

typedef struct tx_cmd {
    uint16_t opcode;
    uint8_t response;      /* event the controller would send: Command Status or Complete */
} tx_cmd;

/* Commands that transmit or make the controller respond over the air.  Scan-enable
 * commands are handled separately (they depend on the scan parameters / value). */
static const tx_cmd always_tx[] = {
    { 0x0401, R_STATUS },   /* Inquiry */
    { 0x0403, R_COMPLETE }, /* Periodic Inquiry Mode */
    { 0x0405, R_STATUS },   /* Create Connection */
    { 0x0409, R_STATUS },   /* Accept Connection Request */
    { 0x0419, R_STATUS },   /* Remote Name Request */
    { 0x0428, R_STATUS },   /* Setup Synchronous Connection */
    { 0x0429, R_STATUS },   /* Accept Synchronous Connection Request */
    { 0x043d, R_STATUS },   /* Enhanced Setup Synchronous Connection */
    { 0x043e, R_STATUS },   /* Enhanced Accept Synchronous Connection Request */
    { 0x200a, R_COMPLETE }, /* LE Set Advertising Enable (any value refused when enabling: see below) */
    { 0x200d, R_STATUS },   /* LE Create Connection */
    { 0x2039, R_COMPLETE }, /* LE Set Extended Advertising Enable */
    { 0x2040, R_COMPLETE }, /* LE Set Periodic Advertising Enable */
    { 0x2043, R_STATUS },   /* LE Extended Create Connection */
    { 0x2064, R_STATUS },   /* LE Create CIS */
    { 0x2068, R_COMPLETE }, /* LE Create BIG */
};

static int synth(uint8_t kind, uint16_t opcode, uint8_t *resp, size_t cap, size_t *len)
{
    if (!resp || !len || cap < 6)
        return BCMBT_E_INVAL;
    if (kind == R_STATUS) {
        resp[0] = 0x0f; resp[1] = 4; resp[2] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED; resp[3] = 1;
        bcmbt_put16(resp + 4, opcode);
    } else {
        resp[0] = 0x0e; resp[1] = 4; resp[2] = 1;
        bcmbt_put16(resp + 3, opcode);
        resp[5] = BCMBT_HCI_STATUS_COMMAND_DISALLOWED;
    }
    *len = 6;
    return 0;
}

void bcmbt_policy_init(bcmbt_policy *p, bcmbt_policy_mode mode)
{
    memset(p, 0, sizeof(*p));
    p->mode = mode;
}

/* LE Set Extended Scan Parameters: own_addr(1) filter(1) phys(1), then per set PHY:
 * type(1) interval(2) window(2).  Returns 1 active, 0 passive, -1 malformed. */
static int ext_scan_active(const uint8_t *pr, size_t plen)
{
    size_t need = 3, i, n = 0;
    uint8_t phys;
    if (plen < 3)
        return -1;
    phys = pr[2];
    for (i = 0; i < 8; i++)
        n += (phys >> i) & 1u;
    need += 5u * n;
    if (n == 0 || plen != need)
        return -1;
    for (i = 0; i < n; i++)
        if (pr[3 + 5 * i] != 0)
            return 1;
    return 0;
}

int bcmbt_policy_check(bcmbt_policy *p, const uint8_t *cmd, size_t len,
                       uint8_t *resp, size_t cap, size_t *resp_len)
{
    uint16_t op;
    uint8_t plen;
    const uint8_t *pr;
    size_t i;
    int r;

    if (!p || !cmd || !resp_len)
        return BCMBT_E_INVAL;
    *resp_len = 0;
    if (len < 3 || (size_t)cmd[2] + 3u != len) {
        if (p->mode == BCMBT_POLICY_OPEN)
            return BCMBT_E_INVAL;
        p->refused++;
        return len >= 2 ? (synth(R_COMPLETE, bcmbt_get16(cmd), resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL)
                        : BCMBT_E_INVAL;
    }
    op = bcmbt_get16(cmd);
    plen = cmd[2];
    pr = cmd + 3;

    /* scan state is tracked in both modes so a later switch to RECEIVE_ONLY is exact */
    if (op == 0x200b && plen == 7)                  /* LE Set Scan Parameters */
        p->legacy_scan_active = pr[0] != 0;
    if (op == 0x2041) {                             /* LE Set Extended Scan Parameters */
        r = ext_scan_active(pr, plen);
        if (r < 0 && p->mode == BCMBT_POLICY_RECEIVE_ONLY) {
            p->refused++;
            return synth(R_COMPLETE, op, resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL;
        }
        if (r >= 0)
            p->ext_scan_active = (uint8_t)r;
    }
    if (p->mode == BCMBT_POLICY_OPEN)
        return 1;

    for (i = 0; i < sizeof(always_tx) / sizeof(always_tx[0]); i++) {
        if (always_tx[i].opcode != op)
            continue;
        /* disabling advertising is always allowed (a no-op on a silent radio) */
        if ((op == 0x200a && plen == 1 && pr[0] == 0) || (op == 0x2039 && plen >= 1 && pr[0] == 0) ||
            (op == 0x2040 && plen >= 1 && pr[0] == 0))
            return 1;
        p->refused++;
        return synth(always_tx[i].response, op, resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL;
    }
    if (op == 0x0c1a) {                             /* Write Scan Enable: inquiry/page scan answer */
        if (plen == 1 && pr[0] == 0)
            return 1;
        p->refused++;
        return synth(R_COMPLETE, op, resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL;
    }
    if (op == 0x200c) {                             /* LE Set Scan Enable */
        if (plen == 2 && (pr[0] == 0 || !p->legacy_scan_active))
            return 1;
        p->refused++;
        return synth(R_COMPLETE, op, resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL;
    }
    if (op == 0x2042) {                             /* LE Set Extended Scan Enable */
        if (plen == 6 && (pr[0] == 0 || !p->ext_scan_active))
            return 1;
        p->refused++;
        return synth(R_COMPLETE, op, resp, cap, resp_len) == 0 ? 0 : BCMBT_E_INVAL;
    }
    return 1;
}
