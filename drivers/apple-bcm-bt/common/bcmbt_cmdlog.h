/* SPDX-License-Identifier: MIT */
/*
 * Diagnostic log of the HCI commands the host stack sends (B5 bring-up): every refused
 * opcode (first 16 distinct with counts, plus the last one), the first 64 stack
 * commands in order with the HCI status of their Command Complete / Command Status, and
 * the first 16 controller answers with a non-zero HCI status, whatever their position
 * (0.0.7.0: EXP2594 placed the BthMini 18 source among commands 32-55).
 * Opcodes and status bytes only: no parameters, so no address or key can leak.
 */
#ifndef BCMBT_CMDLOG_H
#define BCMBT_CMDLOG_H

#include "bcmbt_wire.h"

#define BCMBT_LOG_REFUSED 16u
#define BCMBT_LOG_SEQ     64u
#define BCMBT_LOG_FAIL    16u
#define BCMBT_LOG_PENDING 0xffu   /* sent to the chip, no Command Complete/Status yet */

typedef struct bcmbt_cmdlog {
    uint16_t refused_op[BCMBT_LOG_REFUSED];
    uint16_t refused_count[BCMBT_LOG_REFUSED];
    uint32_t refused_distinct;    /* may exceed the table: overflow is counted */
    uint32_t refused_total;
    uint16_t refused_last;
    uint16_t seq_op[BCMBT_LOG_SEQ];
    uint8_t seq_status[BCMBT_LOG_SEQ];   /* HCI status, 0x0C for a policy refusal */
    uint8_t seq_refused[BCMBT_LOG_SEQ];  /* 1 = answered by the policy, not the chip */
    uint32_t seq_n;
    uint16_t fail_op[BCMBT_LOG_FAIL];    /* controller answers with status != 0, in order */
    uint8_t fail_status[BCMBT_LOG_FAIL];
    uint8_t fail_index[BCMBT_LOG_FAIL];  /* position in the sequence, 0xFF = none/beyond */
    uint32_t fail_total;
} bcmbt_cmdlog;

void bcmbt_cmdlog_init(bcmbt_cmdlog *l);
/* A stack command refused by the policy (status 0x0C answered locally). */
void bcmbt_cmdlog_refused(bcmbt_cmdlog *l, uint16_t opcode);
/* A stack command passed to the chip. */
void bcmbt_cmdlog_sent(bcmbt_cmdlog *l, uint16_t opcode);
/* An event from the chip: a Command Complete/Status fills the oldest pending entry with
 * the same opcode; one with a non-zero status is also kept in the failure log.  Other
 * events are ignored.  Only controller events come here, never a policy refusal. */
void bcmbt_cmdlog_event(bcmbt_cmdlog *l, const uint8_t *ev, size_t len);
/* Receipt encodings (one DWORD each). */
uint32_t bcmbt_cmdlog_refused_word(const bcmbt_cmdlog *l, unsigned i);  /* op | count << 16 */
uint32_t bcmbt_cmdlog_seq_word(const bcmbt_cmdlog *l, unsigned i);      /* op | status << 16 | refused << 24 | 1 << 31 */
uint32_t bcmbt_cmdlog_fail_word(const bcmbt_cmdlog *l, unsigned i);     /* op | status << 16 | index << 24 */

#endif
