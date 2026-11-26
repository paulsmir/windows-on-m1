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
    int drop_next_reply;
    smc_u64 dropped_reply;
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
