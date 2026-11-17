/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_RTKIT_H
#define APPLE_SMC_RTKIT_H
/*
 * RTKit AP-side state machine for the SMC coprocessor: wake (IOP power INIT -> HELLO ->
 * EPMAP -> IOP ack -> AP power ON -> STARTEP 0x20 -> SMC INITIALIZE -> shared buffer),
 * post-boot system-endpoint responder (syslog/ioreport echo, buffer requests inside SRAM
 * only, crash detection) and quiesce (AP QUIESCED, IOP QUIESCED).
 *
 * Message formats follow the observable behaviour of Asahi drivers/soc/apple/rtkit.c
 * (GPL-2.0-only OR MIT; MIT option, Copyright The Asahi Linux Contributors) and m1n1
 * src/rtkit.c (MIT, this tree). Pure logic, no I/O: the caller moves messages between this
 * machine and the ASC mailbox and supplies time-outs.
 */
#include "smc_proto.h"

#define RTK_EP_MGMT 0x00u
#define RTK_EP_CRASHLOG 0x01u
#define RTK_EP_SYSLOG 0x02u
#define RTK_EP_DEBUG 0x03u
#define RTK_EP_IOREPORT 0x04u
#define RTK_EP_OSLOG 0x08u
#define RTK_EP_TRACEKIT 0x0au

#define RTK_MGMT_HELLO 1u
#define RTK_MGMT_HELLO_REPLY 2u
#define RTK_MGMT_STARTEP 5u
#define RTK_MGMT_SET_IOP_PWR 6u
#define RTK_MGMT_IOP_PWR_ACK 7u
#define RTK_MGMT_EPMAP 8u
#define RTK_MGMT_SET_AP_PWR 0xbu /* ack uses the same type */

#define RTK_PWR_QUIESCED 0x10u
#define RTK_PWR_ON 0x20u
#define RTK_PWR_INIT 0x220u

#define RTK_VERSION_MIN 11u
#define RTK_VERSION_MAX 12u

enum rtk_phase {
    RTK_IDLE = 0,       /* nothing sent */
    RTK_WAKE_SENT,      /* IOP power INIT sent, waiting HELLO / EPMAP / ack */
    RTK_AP_ON_SENT,     /* IOP is on, AP power ON sent */
    RTK_INIT_SENT,      /* STARTEP 0x20 + SMC INITIALIZE sent, waiting the shared buffer */
    RTK_READY,          /* SMC commands may be issued */
    RTK_QUIESCE_AP,     /* AP QUIESCED sent */
    RTK_QUIESCE_IOP,    /* IOP QUIESCED sent */
    RTK_QUIESCED,
    RTK_FAULT
};

enum rtk_fault {
    RTK_FAULT_NONE = 0,
    RTK_FAULT_VERSION,        /* HELLO outside 11..12 */
    RTK_FAULT_CRASHED,        /* crashlog after its buffer was set up */
    RTK_FAULT_BUFFER,         /* a buffer request outside SRAM or asking for AP memory */
    RTK_FAULT_SHMEM,          /* SMC shared buffer outside SRAM */
    RTK_FAULT_NO_SMC_EP,      /* EPMAP complete without endpoint 0x20 */
    RTK_FAULT_UNEXPECTED,     /* message that this phase cannot accept */
    RTK_FAULT_TIMEOUT,        /* set by the caller */
    RTK_FAULT_NO_EPMAP        /* IOP power ack ON before a complete EPMAP (wake review D3) */
};

/* Flags recorded for telemetry: what the firmware actually did. */
#define RTK_F_HELLO 0x01u
#define RTK_F_EPMAP 0x02u
#define RTK_F_NO_HELLO 0x04u      /* IOP acked ON without a HELLO (already-running session) */
#define RTK_F_SYSLOG_BUF 0x08u
#define RTK_F_CRASHLOG_BUF 0x10u
#define RTK_F_IOREPORT_BUF 0x20u
#define RTK_F_OSLOG_BUF 0x40u
#define RTK_F_UNKNOWN_MSG 0x80u
#define RTK_F_LIVE 0x200u         /* endpoint 0x20 answered without any RTKit handshake */
#define RTK_F_WOKEN 0x400u        /* this AP sent the IOP power INIT (owns the session) */
#define RTK_F_STALE_PROBE 0x800u  /* a late live-probe reply seen in INIT_SENT and ignored */

struct rtk_msg {
    smc_u8 ep;
    smc_u64 msg;
};

struct rtk_state {
    enum rtk_phase phase;
    enum rtk_fault fault;
    smc_u32 flags;
    smc_u32 version;
    smc_u32 endpoints[8];     /* 256-bit endpoint map */
    smc_u32 iop_state, ap_state;
    smc_u64 sram_base, sram_size;
    smc_u64 shmem;            /* SMC shared buffer PA (inside SRAM) */
    smc_u64 crashlog_iova;    /* 0 until the crashlog buffer request */
    smc_u32 syslog_acks, ioreport_acks, unknown_msgs, notifications;
};

#define RTK_MAX_OUT 8u
struct rtk_out {
    smc_u32 count;
    struct rtk_msg m[RTK_MAX_OUT];
};

void rtk_init(struct rtk_state *s, smc_u64 sram_base, smc_u64 sram_size);
/* Starts the wake: emits IOP power INIT. */
void rtk_start_wake(struct rtk_state *s, struct rtk_out *out);
/*
 * Feeds one received message. Replies to emit go to *out. SMC endpoint messages received in
 * RTK_READY are NOT consumed: the return value is 1 when the caller must handle (ep 0x20,
 * msg) itself (a command reply or a notification), 0 otherwise.
 */
int rtk_receive(struct rtk_state *s, smc_u8 ep, smc_u64 msg, struct rtk_out *out);
/* Starts the quiesce from RTK_READY: emits AP power QUIESCED. */
int rtk_start_quiesce(struct rtk_state *s, struct rtk_out *out);
void rtk_timeout(struct rtk_state *s);
int rtk_has_endpoint(const struct rtk_state *s, smc_u32 ep);
int rtk_running(const struct rtk_state *s);
#define SMC_LIVE_PROBE_ID 15u /* id of the live-attach READ_KEY "#KEY" */

/* Builders exposed for tests. */
smc_u64 rtk_mgmt(smc_u32 type, smc_u64 payload);
smc_u32 rtk_mgmt_type(smc_u64 msg);

#endif
