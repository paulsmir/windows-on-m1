/* SPDX-License-Identifier: MIT */
/* See bcmbt_cmdlog.h. */
#include "bcmbt_cmdlog.h"
#include "bcmbt_hci.h"

#include <string.h>

void bcmbt_cmdlog_init(bcmbt_cmdlog *l)
{
    memset(l, 0, sizeof(*l));
    l->fail_other_seq = 0xffffffffu;
}

static void seq_add(bcmbt_cmdlog *l, uint16_t op, uint8_t status, uint8_t refused)
{
    uint32_t t = l->tail_n % BCMBT_LOG_TAIL;
    l->tail_op[t] = op;
    l->tail_status[t] = status;
    l->tail_refused[t] = refused;
    if (l->tail_n != 0xffffffffu)
        l->tail_n++;
    if (l->seq_n < BCMBT_LOG_SEQ) {
        l->seq_op[l->seq_n] = op;
        l->seq_status[l->seq_n] = status;
        l->seq_refused[l->seq_n] = refused;
    }
    if (l->seq_n != 0xffffffffu)
        l->seq_n++;
}

void bcmbt_cmdlog_refused(bcmbt_cmdlog *l, uint16_t op)
{
    uint32_t i, n = l->refused_distinct < BCMBT_LOG_REFUSED ? l->refused_distinct : BCMBT_LOG_REFUSED;
    l->refused_total++;
    l->refused_last = op;
    for (i = 0; i < n; i++) {
        if (l->refused_op[i] == op) {
            if (l->refused_count[i] != 0xffffu)
                l->refused_count[i]++;
            seq_add(l, op, 0x0cu, 1);
            return;
        }
    }
    if (n < BCMBT_LOG_REFUSED) {
        l->refused_op[n] = op;
        l->refused_count[n] = 1;
    }
    l->refused_distinct++;   /* counts distinct opcodes beyond the table too (approx. once full) */
    seq_add(l, op, 0x0cu, 1);
}

void bcmbt_cmdlog_sent(bcmbt_cmdlog *l, uint16_t op)
{
    seq_add(l, op, BCMBT_LOG_PENDING, 0);
}

void bcmbt_cmdlog_event(bcmbt_cmdlog *l, const uint8_t *ev, size_t len)
{
    bcmbt_cmd_status s;
    uint32_t i, n = l->seq_n < BCMBT_LOG_SEQ ? l->seq_n : BCMBT_LOG_SEQ;
    uint8_t idx = 0xffu;
    uint32_t abs_seq = 0xffffffffu;   /* absolute sequence number of the answered command */
    if (ev && len >= 3 && (size_t)ev[1] + 2u == len) {
        if (ev[0] == 0x05 && len == 6) {               /* Disconnection Complete: reason */
            uint32_t k, m = l->disc_distinct < BCMBT_LOG_DISC ? l->disc_distinct : BCMBT_LOG_DISC;
            l->disc_total++;
            for (k = 0; k < m && l->disc_reason[k] != ev[5]; k++)
                ;
            if (k < m) {
                if (l->disc_count[k] != 0xffffu)
                    l->disc_count[k]++;
            } else {
                if (m < BCMBT_LOG_DISC) {
                    l->disc_reason[m] = ev[5];
                    l->disc_count[m] = 1;
                }
                l->disc_distinct++;
            }
        } else if (ev[0] == 0x3e) {                    /* LE Meta: subevent */
            l->le_meta[ev[2] < 15u ? ev[2] : 15u]++;
        } else if (ev[0] == 0x10 && len == 3) {        /* Hardware Error: Hardware_Code */
            if (l->hw_error != 0xffffffffu)
                l->hw_error++;
            l->hw_error_last = ev[2];
        } else if (ev[0] == 0x1a && len == 3) {        /* Data Buffer Overflow: Link_Type */
            if (l->buf_overflow != 0xffffffffu)
                l->buf_overflow++;
            l->buf_overflow_last = ev[2];
        }
    }
    if (bcmbt_hci_parse_cmd_event(ev, len, &s) != 1 || s.opcode == 0)
        return;
    for (i = 0; i < n; i++) {
        if (l->seq_op[i] == s.opcode && l->seq_status[i] == BCMBT_LOG_PENDING && !l->seq_refused[i]) {
            l->seq_status[i] = s.status;
            idx = (uint8_t)i;
            break;
        }
    }
    {   /* the tail ring: oldest pending entry with this opcode */
        uint32_t m = l->tail_n < BCMBT_LOG_TAIL ? l->tail_n : BCMBT_LOG_TAIL, k;
        uint32_t first = l->tail_n < BCMBT_LOG_TAIL ? 0u : l->tail_n % BCMBT_LOG_TAIL;
        for (k = 0; k < m; k++) {
            uint32_t j = (first + k) % BCMBT_LOG_TAIL;
            if (l->tail_op[j] == s.opcode && l->tail_status[j] == BCMBT_LOG_PENDING && !l->tail_refused[j]) {
                l->tail_status[j] = s.status;
                if (l->tail_n != 0xffffffffu)   /* saturated count: position unknown */
                    abs_seq = l->tail_n - m + k;
                break;
            }
        }
    }
    if (s.status != 0) {
        if (l->fail_total < BCMBT_LOG_FAIL) {
            l->fail_op[l->fail_total] = s.opcode;
            l->fail_status[l->fail_total] = s.status;
            l->fail_index[l->fail_total] = idx;
        }
        if (l->fail_total != 0xffffffffu)
            l->fail_total++;
        if (!(s.opcode == 0x200a && s.status == 0x0c)) {   /* not the advertising-cycle pattern */
            if (l->fail_other != 0xffffffffu)
                l->fail_other++;
            l->fail_other_op = s.opcode;
            l->fail_other_status = s.status;
            l->fail_other_seq = abs_seq;
        }
    }
}

uint32_t bcmbt_cmdlog_fail_word(const bcmbt_cmdlog *l, unsigned i)
{
    if (i >= BCMBT_LOG_FAIL || i >= l->fail_total)
        return 0;
    return (uint32_t)l->fail_op[i] | ((uint32_t)l->fail_status[i] << 16) | ((uint32_t)l->fail_index[i] << 24);
}

uint32_t bcmbt_cmdlog_refused_word(const bcmbt_cmdlog *l, unsigned i)
{
    if (i >= BCMBT_LOG_REFUSED || i >= l->refused_distinct)
        return 0;
    return (uint32_t)l->refused_op[i] | ((uint32_t)l->refused_count[i] << 16);
}

uint32_t bcmbt_cmdlog_seq_word(const bcmbt_cmdlog *l, unsigned i)
{
    if (i >= BCMBT_LOG_SEQ || i >= l->seq_n)
        return 0;
    return (uint32_t)l->seq_op[i] | ((uint32_t)l->seq_status[i] << 16) |
           ((uint32_t)l->seq_refused[i] << 24) | 0x80000000u;
}

uint32_t bcmbt_cmdlog_tail_word(const bcmbt_cmdlog *l, unsigned i)
{
    uint32_t m = l->tail_n < BCMBT_LOG_TAIL ? l->tail_n : BCMBT_LOG_TAIL;
    uint32_t first = l->tail_n < BCMBT_LOG_TAIL ? 0u : l->tail_n % BCMBT_LOG_TAIL, j;
    if (i >= m)
        return 0;
    j = (first + i) % BCMBT_LOG_TAIL;
    return (uint32_t)l->tail_op[j] | ((uint32_t)l->tail_status[j] << 16) |
           ((uint32_t)l->tail_refused[j] << 24) | 0x80000000u;
}

uint32_t bcmbt_cmdlog_disc_word(const bcmbt_cmdlog *l, unsigned i)
{
    if (i >= BCMBT_LOG_DISC || i >= l->disc_distinct)
        return 0;
    return (uint32_t)l->disc_reason[i] | ((uint32_t)l->disc_count[i] << 16);
}

void bcmbt_cmdlog_acl(bcmbt_cmdlog *l, int dir, const uint8_t *pkt, size_t len)
{
    uint32_t *c = dir ? l->acl_tx : l->acl_rx;
    unsigned pb, k;
    uint16_t cid;
    if (!pkt || len < 4) {
        c[5]++;
        return;
    }
    pb = (pkt[1] >> 4) & 3u;                 /* Packet_Boundary flag */
    if (pb == 1u) {                           /* continuing fragment */
        c[4]++;
        return;
    }
    if (len < 8) {                            /* start fragment without a full L2CAP header */
        c[5]++;
        return;
    }
    cid = bcmbt_get16(pkt + 6);               /* L2CAP: length(2), CID(2) after the HCI header */
    k = cid == 0x0004 ? 0u : cid == 0x0005 ? 1u : cid == 0x0006 ? 2u : 3u;
    c[k]++;
}
