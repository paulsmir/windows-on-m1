/* SPDX-License-Identifier: MIT */
/* See bcmbt_cmdlog.h. */
#include "bcmbt_cmdlog.h"
#include "bcmbt_hci.h"

#include <string.h>

void bcmbt_cmdlog_init(bcmbt_cmdlog *l)
{
    memset(l, 0, sizeof(*l));
}

static void seq_add(bcmbt_cmdlog *l, uint16_t op, uint8_t status, uint8_t refused)
{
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
    if (bcmbt_hci_parse_cmd_event(ev, len, &s) != 1 || s.opcode == 0)
        return;
    for (i = 0; i < n; i++) {
        if (l->seq_op[i] == s.opcode && l->seq_status[i] == BCMBT_LOG_PENDING && !l->seq_refused[i]) {
            l->seq_status[i] = s.status;
            idx = (uint8_t)i;
            break;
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
