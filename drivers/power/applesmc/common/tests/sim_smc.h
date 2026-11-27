/* SPDX-License-Identifier: MIT */
/* Host simulator of an SMC RTKit coprocessor behind an ASC mailbox (tests only). */
#ifndef SIM_SMC_H
#define SIM_SMC_H
#include "../smc_client.h"

#define SIM_Q 64
#define SIM_KEYS 64
#define SIM_LOG 512

struct sim_key {
    smc_key key;
    smc_u32 type;
    smc_u8 size, flags;
    smc_u8 data[32];
};

struct sim_smc {
    /* mailbox */
    smc_u64 i2a0[SIM_Q], i2a1[SIM_Q];
    smc_u64 i2a_vis[SIM_Q];    /* time the message becomes visible (reply latency) */
    smc_u64 reply_delay_us;    /* latency of every firmware message */
    smc_u32 i2a_head, i2a_count;
    smc_u64 pending_send0;
    /* firmware */
    smc_u64 sram_base;
    smc_u8 sram[0x2000];       /* first 8 KiB of SRAM: shmem at sram_base + 0x1000 */
    smc_u64 shmem;
    struct sim_key keys[SIM_KEYS];
    smc_u32 nkeys;
    int hello;                 /* send HELLO + EPMAP after INIT (else just ack) */
    smc_u32 hello_min, hello_max;
    smc_u64 shmem_override;    /* != 0: report this shared buffer instead */
    int drop_next_reply;       /* drop this many next SMC replies (count down) */
    smc_u64 dropped_reply;     /* the last one dropped */
    smc_u64 dropped[8];        /* every dropped reply, in order (first 8) */
    smc_u32 ndropped;
    int a2i_hold;              /* one-shot: the next SMC command is never taken from A2I */
    int a2i_held;              /* a message sits untaken in A2I (control reads not-empty) */
    int a2i_full;              /* A2I reads FULL (nothing can be written) */
    smc_u64 a2i_full_until;    /* != 0: A2I reads FULL while now < this */
    int a2i_defer;             /* one-shot: the next SMC command (after any hold) stays queued
                                * behind a held one until the next stall, then both are drained
                                * in FIFO order (the held one dropped, this one answered) */
    smc_u64 a2i_deferred;      /* that queued command */
    int a2i_deferred_n;
    smc_u64 a2i_take_held_at;  /* != 0: at this time the SMC takes the held message (no reply) */
    smc_u8 a2i_r, a2i_w;       /* FIFO pointers (CONTROL RPTR/WPTR, 4 bits) */
    smc_u64 inject_before_reply; /* != 0: pushed just before the next SMC reply, then cleared */
    smc_u32 irq;               /* "interrupts": one per message pushed to I2A */
    int crash_after_commands;  /* >0: send a crashlog after this many SMC commands */
    smc_u32 smc_commands;
    int ntap;                  /* NTAP value (notifications) */
    int require_wake;          /* endpoint 0x20 silent until an IOP power INIT */
    int awake;
    int mute;                  /* never answer anything */
    /* observed AP -> IOP traffic */
    struct rtk_msg log[SIM_LOG];
    smc_u32 nlog;
    smc_u64 now;
    smc_u64 preempt_on_write_us; /* one-shot: the clock jumps this much between A2I SEND0 and
                                  * SEND1 (thread descheduled before the write lands, EXP2995 V1) */
    smc_u64 preempt_us;        /* one-shot: the next stall also advances the clock this much
                                * (the polling thread descheduled past its deadline, EXP2967) */
};

void sim_init(struct sim_smc *s, smc_u64 sram_base);
void sim_add_key(struct sim_smc *s, const char *k, const char *type, smc_u8 size, smc_u8 flags,
                 const void *data);
void sim_push(struct sim_smc *s, smc_u8 ep, smc_u64 msg);
void sim_platform(struct sim_smc *s, struct smc_platform *p);
/* J313-like battery key set; layout27 = 1 => BCF0 is 1 byte and B0RM little-endian. */
void sim_battery_keys(struct sim_smc *s, int layout27, int on_ac, int charging);
#endif
