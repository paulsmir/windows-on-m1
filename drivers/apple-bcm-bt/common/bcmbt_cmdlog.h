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
#define BCMBT_LOG_TAIL    16u   /* last stack commands (0.0.15.0) */
#define BCMBT_LOG_DISC    8u    /* distinct Disconnection Complete reasons */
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
    /* 0.0.15.0 (EXP2664: the first 64 commands did not reach the failing part) */
    uint16_t tail_op[BCMBT_LOG_TAIL];    /* ring of the last commands, oldest at tail_n % N */
    uint8_t tail_status[BCMBT_LOG_TAIL], tail_refused[BCMBT_LOG_TAIL];
    uint32_t tail_n;                     /* commands entered (= seq_n) */
    uint8_t disc_reason[BCMBT_LOG_DISC]; /* Disconnection Complete reasons, first 8 distinct */
    uint16_t disc_count[BCMBT_LOG_DISC];
    uint32_t disc_distinct, disc_total;
    uint32_t le_meta[16];                /* LE Meta events by subevent (15 = 15 and above) */
    /* ACL packets by L2CAP channel of a start fragment: 0 = CID 0004 (ATT), 1 = 0005 (LE
     * signalling), 2 = 0006 (SMP), 3 = other CID, 4 = continuation fragment, 5 = too short */
    uint32_t acl_rx[6], acl_tx[6];
    /* 0.0.20.0: controller-side failures that the stack answers with a reset */
    uint32_t hw_error;          /* HCI Hardware Error events (0x10) */
    uint8_t hw_error_last;      /* its Hardware_Code */
    uint8_t buf_overflow_last;  /* Data Buffer Overflow (0x1A) Link_Type: 0 SCO, 1 ACL */
    uint32_t buf_overflow;      /* Data Buffer Overflow events */
    /* next package (EXP2750 soak): failures that are NOT the tier-4 advertising-cycle
     * pattern (opcode 0x200A answered 0x0C), for any run length; the last one's opcode,
     * status and absolute sequence number (0xFFFFFFFF = its command had already left the
     * tail ring, or none yet).  fail_total and the first-16 entries are unchanged. */
    uint32_t fail_other;
    uint16_t fail_other_op;
    uint8_t fail_other_status;
    uint32_t fail_other_seq;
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
/* i-th of the last BCMBT_LOG_TAIL commands, oldest first; seq_word encoding; 0 = none */
uint32_t bcmbt_cmdlog_tail_word(const bcmbt_cmdlog *l, unsigned i);
uint32_t bcmbt_cmdlog_disc_word(const bcmbt_cmdlog *l, unsigned i);     /* reason | count << 16 */
/* An ACL packet (raw HCI ACL, no H4 byte), dir 0 = received, 1 = sent: counted by channel.
 * Only the header fields are read; nothing is stored. */
void bcmbt_cmdlog_acl(bcmbt_cmdlog *l, int dir, const uint8_t *pkt, size_t len);

#endif
