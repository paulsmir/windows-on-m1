/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_CLIENT_H
#define APPLE_SMC_CLIENT_H
/*
 * Polled SMC client: ASC mailbox I/O + RTKit state machine + SMC commands + battery poll.
 * Mailbox layout: m1n1 src/asc.c (MIT, this tree): A2I_CONTROL 0x110 (bit16 FULL),
 * I2A_CONTROL 0x114 (bit17 EMPTY), A2I SEND0/1 0x800/0x808, I2A RECV0/1 0x830/0x838,
 * msg1 = endpoint. Register access, the shared buffer and time come from the platform
 * (KMDF glue or the host test simulator). v1 never builds a key write (smc_policy_read_only).
 */
#include "smc_proto.h"
#include "smc_rtkit.h"
#include "smc_battery.h"
#include "smc_events.h"

#define SMC_MBOX_A2I_CONTROL 0x110u
#define SMC_MBOX_I2A_CONTROL 0x114u
#define SMC_MBOX_FULL (1u << 16)
#define SMC_MBOX_EMPTY (1u << 17)
#define SMC_MBOX_A2I_SEND0 0x800u
#define SMC_MBOX_A2I_SEND1 0x808u
#define SMC_MBOX_I2A_RECV0 0x830u
#define SMC_MBOX_I2A_RECV1 0x838u

struct smc_platform {
    void *ctx;
    smc_u32 (*read32)(void *ctx, smc_u32 off);
    smc_u64 (*read64)(void *ctx, smc_u32 off);
    void (*write64)(void *ctx, smc_u32 off, smc_u64 v);
    /* Copies len bytes from the shared buffer (SRAM PA `pa`) into buf. */
    void (*shmem_read)(void *ctx, smc_u64 pa, smc_u8 *buf, smc_u32 len);
    smc_u64 (*now_us)(void *ctx);
    void (*stall_us)(void *ctx, smc_u32 us);
    /* Optional (interrupt mode): receive one message from the ISR ring instead of reading
     * the I2A FIFO directly. Returns 1 with (m0, m1) or 0 when nothing is waiting. */
    int (*recv)(void *ctx, smc_u64 *m0, smc_u64 *m1);
    /* Optional: mailbox interrupts taken so far (timeout records only; NULL counts 0). */
    smc_u32 (*irq_count)(void *ctx);
};

#define SMC_EVENT_RING 16u
struct smc_client_stats {
    smc_u32 commands, timeouts, errors, id_mismatch, mbox_full, notifications, events_dropped;
    smc_u32 keys_checked, keys_usable, keys_mismatch;
    smc_u32 keys_negative; /* signed-declared unsigned key read negative: not stored */
    /* PWR-B0: every message written to the mailbox, by endpoint class */
    smc_u32 sent_mgmt, sent_system, sent_smc;
    /* EXP2787: reads that failed during the live key probe (a census of absent keys and the
     * BCF0 size search), kept out of `errors`, which counts runtime failures only. */
    smc_u32 probe_misses;
    smc_u32 mbox_ep_high, send_dropped;
    smc_u32 discarded;           /* stale SMC-endpoint replies dropped before a session's first command */
    smc_u32 sweep_mgmt;          /* RTKit management messages seen before a session: count only */
    /* EXP2981 (0.1.0.21): every message read from the I2A side, and what each timeout was */
    smc_u32 received;
    smc_u32 timeouts_absent;     /* our message left A2I (SMC took it) and no reply came */
    smc_u32 timeouts_tx;         /* our message was not taken: A2I full to the deadline, or not
                                  * empty at the timeout (our send defect, never the SMC's) */
    smc_u32 retries_ok, retries_failed; /* READ retried once after a timeout */
};

/* One record per command timeout (EXP2981). Mailbox control words are raw A2I/I2A CONTROL reads;
 * SMC_MBOX_EMPTY in a2i_at_timeout means the SMC had taken our message. */
#define SMC_TIMEOUT_RECORDS 8u
enum smc_to_outcome {
    SMC_TO_NOT_RETRIED = 0, /* not a READ, or the session faulted first */
    SMC_TO_RETRY_OK,        /* the READ was retried with a new id and that reply came */
    SMC_TO_RETRY_FAILED,    /* the retry did not get its reply either */
    SMC_TO_IS_RETRY         /* this timeout was the retry itself */
};
struct smc_timeout_record {
    smc_u32 seq;           /* 1-based timeout number in this session */
    smc_u32 elapsed_us;    /* send -> timeout decision */
    smc_u8 msg_type;       /* SMC command byte (0x10 READ_KEY ...) */
    smc_u8 key_class;      /* READ_KEY: first key character; else 0 (no key names kept) */
    smc_u8 tx_written;     /* 1: written to A2I; 0: A2I stayed full to the deadline */
    smc_u8 outcome;        /* enum smc_to_outcome */
    smc_u32 a2i_before, a2i_after, a2i_at_timeout, i2a_at_timeout;
    smc_u32 tx_total, rx_total;   /* mailbox writes / reads before this send */
    smc_u32 rx_since_send, irq_since_send;
    smc_u32 late_drained;  /* drain ATTEMPTS after the deadline (0.1.0.21 wire meaning): the last
                            * one found the FIFO empty or hit the cap, so messages drained after
                            * the deadline = late_drained - 1; 0 when the send itself timed out */
    /* 0.1.0.22 (EXP2995): where the time went and what A2I looked like around the retry.
     * CONTROL fields (m1n1 proxyclient hw/asc.py R_MBOX_CTRL): FIFOCNT 23:20, OVERFLOW 18,
     * EMPTY 17, FULL 16, RPTR 15:12, WPTR 11:8, ENABLE 0. */
    smc_u32 write_us;          /* send start -> both A2I words written (includes the not-FULL wait) */
    smc_u32 full_wait_us;      /* of that: waiting for A2I not FULL (0 = never full) */
    smc_u32 a2i_prev_ok;       /* A2I after the write of the last answered command */
    smc_u32 i2a_prev_ok;       /* I2A right after that command's reply was read */
    smc_u32 prev_ok_age_us;    /* that reply -> this send (0xffffffff: none yet) */
    smc_u32 probe_a2i, probe_i2a; /* SMC_RETRY_PROBE_US after the timeout, before the retry */
    smc_u32 probe_delay_us;    /* timeout decision -> probe (0: no probe, i.e. not retried) */
    smc_u32 retry_a2i_before, retry_a2i_after, retry_i2a_after; /* around the retry's write */
    smc_u32 retry_write_us, retry_full_wait_us;
    smc_u32 retry_a2i_reply, retry_i2a_reply; /* when the retry's reply was read (0: none) */
    smc_u32 retry_reply_us;    /* retry send start -> its reply (0: none) */
    /* 0.1.0.23: when, which key, which caller (bench timeline) */
    smc_u64 send_us;           /* platform clock (Windows: interrupt time, us since boot) at send start */
    smc_u32 retry_offset_us;   /* original send start -> retry send start (0: no retry) */
    smc_u32 key;               /* READ_KEY: the key; else 0 */
    smc_u32 caller;            /* enum smc_caller set by the platform before the request */
};

/* Mailbox snapshot of the last command() (0.1.0.22). */
struct smc_cmd_snap {
    smc_u32 a2i_before, a2i_after, i2a_after;
    smc_u32 write_us, full_wait_us;
    smc_u32 a2i_reply, i2a_reply, reply_us; /* 0 when no reply */
};
#define SMC_RETRY_PROBE_US 10000u

/* Who issued the current request (0.1.0.23 timeout records). Set by the platform glue under
 * its lock before calling into the client; the client never interprets it. */
enum smc_caller {
    SMC_CALLER_UNKNOWN = 0,
    SMC_CALLER_KEYPATH,   /* IOCTL_APPLESMC_KEY: the sensor logger tool */
    SMC_CALLER_THERMAL,   /* zone sensor reads (PWR11) */
    SMC_CALLER_BATTERY,   /* battery poll / battery class queries */
    SMC_CALLER_EVENTS,    /* lid / power button reads */
    SMC_CALLER_START      /* bring-up, key probe */
};

/* Per battery key: the GET_KEY_INFO answer and why the key is (not) used (telemetry v4). */
enum smc_kverdict {
    SMC_KV_UNCHECKED = 0,
    SMC_KV_ABSENT,       /* GET_KEY_INFO error: not on this firmware */
    SMC_KV_NOT_READABLE, /* no READ flag */
    SMC_KV_SIZE,         /* declared size differs from the table */
    SMC_KV_TYPE,         /* not an integer type (flt, ioft, ch8* ...) */
    SMC_KV_USABLE,
    SMC_KV_LIVE_OK,      /* live mode (no key-info): a read of the table size succeeded */
    SMC_KV_LIVE_FAIL     /* live mode: that read failed or the key is wider than 4 bytes */
};
struct smc_kinfo {
    smc_u32 type;
    smc_u8 size, flags, verdict;
    smc_u8 result; /* live mode: SMC result byte of the failing probe read (0x84 not found ...) */
};

struct smc_client {
    struct smc_platform p;
    struct rtk_state rtk;
    struct smc_ids ids;
    const struct smc_write_policy *policy;
    smc_u32 cmd_timeout_us;
    struct smc_client_stats stats;
    smc_u32 ev[SMC_EVENT_RING];
    smc_u32 ev_head, ev_count;
    smc_u64 reply;               /* last SMC command reply (one command outstanding) */
    smc_u8 reply_valid;
    smc_u8 consecutive_timeouts;
    /* battery key probe */
    smc_u32 battery_usable;      /* bit per enum smc_bkey */
    smc_u32 battery_decl_signed; /* bit per enum smc_bkey: declared si* (key-info mode) */
    struct smc_kinfo kinfo[SMC_BK_COUNT]; /* what GET_KEY_INFO said, and the verdict */
    smc_u8 bcf0_size;
    smc_u32 key_count;
    /* 1 (default, the reviewed W0 contract): a wake that fails while RTKit runs is quiesced.
     * 0 (PWR-B0 standing mode): never send the RTKit quiesce (EXP2410/EXP2414). */
    smc_u8 quiesce_on_fail;
    smc_u8 last_result; /* SMC result byte of the last failing command (0 = none yet) */
    smc_u8 last_timed_out; /* the last command() ended in a timeout */
    struct smc_timeout_record to_rec[SMC_TIMEOUT_RECORDS]; /* ring: seq n at [(n-1) % N] */
    /* 0.1.0.22 */
    struct smc_cmd_snap last_cmd;
    smc_u64 last_cmd_t_send;      /* send start of the last command() */
    smc_u32 last_full_wait_us;    /* of the last mbox_send */
    smc_u32 ok_a2i, ok_i2a;       /* last answered command: A2I after write, I2A after reply */
    smc_u64 ok_t;                 /* its reply time (0: none yet) */
    smc_u32 caller;               /* enum smc_caller of the current request */
};
SMC_INLINE void smc_client_set_caller(struct smc_client *c, enum smc_caller who) { c->caller = (smc_u32)who; }
/* The timeout record `seq` (1-based) while it is still in the ring, else NULL. */
SMC_INLINE const struct smc_timeout_record *smc_client_timeout_record(const struct smc_client *c,
                                                                     smc_u32 seq)
{
    const struct smc_timeout_record *r = &c->to_rec[(seq - 1u) % SMC_TIMEOUT_RECORDS];
    return (seq && r->seq == seq) ? r : 0;
}

/* PWR-B0: how the session came up (start receipt). */
enum smc_bringup {
    SMC_BU_NONE = 0,
    SMC_BU_LIVE,        /* endpoint answered the probe: session owned by someone else (m1n1) */
    SMC_BU_WOKEN,       /* probe unanswered, W0 wake succeeded */
    SMC_BU_LIVE_FAULT,  /* the probe faulted the client (crash report waiting): nothing more */
    SMC_BU_WAKE_FAILED, /* probe unanswered, wake attempted once and failed: inert */
    SMC_BU_NO_ANSWER    /* probe unanswered, wake not allowed (kill switch) */
};
/* Live attach; if (and only if) the endpoint gave no answer and allow_wake, one W0 wake. */
enum smc_status smc_client_bring_up(struct smc_client *c, int allow_wake, smc_u32 live_us,
                                    smc_u32 wake_us, enum smc_bringup *path);

void smc_client_init(struct smc_client *c, const struct smc_platform *p, smc_u64 sram_base,
                     smc_u64 sram_size);
/* Wake the SMC and wait for the shared buffer. SMC_OK when RTK_READY. */
/*
 * Live attach (default): sends exactly one SMC READ_KEY "#KEY" (id 15) and NO RTKit management
 * message. If the endpoint answers, the client is READY in live mode: reads of <= 4 bytes only
 * (no shared buffer, no key-info, no INITIALIZE). Otherwise the phase returns to IDLE.
 */
enum smc_status smc_client_attach_live(struct smc_client *c, smc_u32 timeout_us);
/* Full RTKit wake (Asahi apple_rtkit_wake): IOP power INIT, HELLO reply, EPMAP replies, system
 * STARTEPs, AP power ON, STARTEP 0x20, SMC INITIALIZE. Only when the platform allows it. */
enum smc_status smc_client_start(struct smc_client *c, smc_u32 timeout_us);
SMC_INLINE int smc_client_is_live(const struct smc_client *c) { return (c->rtk.flags & RTK_F_LIVE) != 0; }
enum smc_status smc_client_read(struct smc_client *c, smc_key key, smc_u8 *buf, smc_u32 size);
enum smc_status smc_client_key_info(struct smc_client *c, smc_key key, struct smc_key_info *info);
enum smc_status smc_client_key_count(struct smc_client *c, smc_u32 *count);
/* GET_KEY_BY_INDEX: the name comes back inline, so it works in live mode too. */
enum smc_status smc_client_key_by_index(struct smc_client *c, smc_u32 index, smc_key *key);
/* Drain pending mailbox messages (system endpoints, notifications). */
void smc_client_service(struct smc_client *c, smc_u32 budget);
int smc_client_pop_event(struct smc_client *c, smc_u32 *id);
enum smc_status smc_client_quiesce(struct smc_client *c, smc_u32 timeout_us);
int smc_client_owns_session(const struct smc_client *c);
int smc_client_needs_service(const struct smc_client *c);
#define SMC_WAKE_STAGE_US 1000000u   /* Asahi rtkit.c: 1 s per EPMAP / IOP ack / AP ack */
#define SMC_INIT_BUDGET_US 500000u   /* Asahi macsmc.c: 500 ms for the INITIALIZE reply */
#define SMC_QUIESCE_ACK_US 1000000u  /* Asahi apple_rtkit_quiesce: 1 s per ack */

/* GET_KEY_INFO for every battery key once; fills battery_usable and bcf0_size. */
enum smc_status smc_client_probe_battery(struct smc_client *c);
/* Read every usable battery key into raw (raw->present marks what was read). */
enum smc_status smc_client_poll_battery(struct smc_client *c, struct smc_battery_raw *raw);

#endif
