/* SPDX-License-Identifier: MIT */
/* RTKit AP-side state machine for the SMC; see smc_rtkit.h for sources and attribution. */
#include "smc_rtkit.h"

#define MGMT_TYPE_SHIFT 52
#define SYS_TYPE(m) ((smc_u32)(((m) >> 52) & 0xffu))
#define OSLOG_TYPE(m) ((smc_u32)(((m) >> 56) & 0xffu))
#define PWR_STATE(m) ((smc_u32)((m) & 0xffffu))
#define BUF_IOVA(m) ((m) & 0xfffffffffffull)          /* [43:0] */
#define BUF_SIZE(m) ((((m) >> 44) & 0xffull) << 12)   /* [51:44] pages */
#define OSLOG_IOVA(m) ((((m) >> 0) & 0xfffffffffull) << 12) /* [35:0] << 12 */
#define EPMAP_LAST (1ull << 51)
#define EPMAP_BASE(m) ((smc_u32)(((m) >> 32) & 0x7u))
#define EPMAP_BITMAP(m) ((smc_u32)((m) & 0xffffffffu))
#define EPMAP_REPLY_MORE 1ull
#define STARTEP_FLAG (1ull << 1)
#define SYSLOG_LOG 5u
#define SYSLOG_INIT 8u
#define BUFFER_REQUEST 1u
#define CRASHLOG_CRASH 1u
#define SMC_SHMEM_SIZE 0x1000ull
#define RTK_F_AP_BUFFER_REFUSED 0x100u

smc_u64 rtk_mgmt(smc_u32 type, smc_u64 payload)
{
    return (payload & ~(0xffull << MGMT_TYPE_SHIFT)) | ((smc_u64)(type & 0xffu) << MGMT_TYPE_SHIFT);
}

smc_u32 rtk_mgmt_type(smc_u64 msg) { return (smc_u32)((msg >> MGMT_TYPE_SHIFT) & 0xffu); }

static void emit(struct rtk_out *o, smc_u8 ep, smc_u64 msg)
{
    if (o && o->count < RTK_MAX_OUT) {
        o->m[o->count].ep = ep;
        o->m[o->count].msg = msg;
        o->count++;
    }
}

static void fault(struct rtk_state *s, enum rtk_fault f)
{
    if (s->phase != RTK_FAULT) {
        s->phase = RTK_FAULT;
        s->fault = f;
    }
}

void rtk_init(struct rtk_state *s, smc_u64 sram_base, smc_u64 sram_size)
{
    smc_u32 i;
    s->phase = RTK_IDLE;
    s->fault = RTK_FAULT_NONE;
    s->flags = 0;
    s->version = 0;
    for (i = 0; i < 8; i++)
        s->endpoints[i] = 0;
    s->iop_state = s->ap_state = 0;
    s->sram_base = sram_base;
    s->sram_size = sram_size;
    s->shmem = 0;
    s->crashlog_iova = 0;
    s->syslog_acks = s->ioreport_acks = s->unknown_msgs = s->notifications = 0;
}

int rtk_has_endpoint(const struct rtk_state *s, smc_u32 ep)
{
    return ep < 256u && ((s->endpoints[ep / 32u] >> (ep % 32u)) & 1u);
}

static int in_sram(const struct rtk_state *s, smc_u64 addr, smc_u64 size)
{
    if (!addr || !size || size > s->sram_size)
        return 0;
    return addr >= s->sram_base && addr - s->sram_base <= s->sram_size - size;
}

void rtk_start_wake(struct rtk_state *s, struct rtk_out *out)
{
    if (s->phase != RTK_IDLE && s->phase != RTK_QUIESCED)
        return;
    s->phase = RTK_WAKE_SENT;
    s->flags |= RTK_F_WOKEN;
    emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_SET_IOP_PWR, RTK_PWR_INIT));
}

static void start_smc(struct rtk_state *s, struct rtk_out *out)
{
    s->phase = RTK_INIT_SENT;
    emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_STARTEP, ((smc_u64)SMC_ENDPOINT << 32) | STARTEP_FLAG));
    emit(out, (smc_u8)SMC_ENDPOINT, smc_msg_initialize(0));
}

static void mgmt_rx(struct rtk_state *s, smc_u64 msg, struct rtk_out *out)
{
    smc_u32 type = rtk_mgmt_type(msg);
    switch (type) {
    case RTK_MGMT_HELLO: {
        smc_u32 minv = (smc_u32)(msg & 0xffffu), maxv = (smc_u32)((msg >> 16) & 0xffffu);
        smc_u32 v = maxv < RTK_VERSION_MAX ? maxv : RTK_VERSION_MAX;
        if (s->phase != RTK_WAKE_SENT) {
            fault(s, RTK_FAULT_UNEXPECTED);
            return;
        }
        if (minv > RTK_VERSION_MAX || maxv < RTK_VERSION_MIN) {
            fault(s, RTK_FAULT_VERSION);
            return;
        }
        s->version = v;
        s->flags |= RTK_F_HELLO;
        emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_HELLO_REPLY, (smc_u64)v | ((smc_u64)v << 16)));
        return;
    }
    case RTK_MGMT_EPMAP: {
        smc_u32 base = EPMAP_BASE(msg), bits = EPMAP_BITMAP(msg), ep;
        smc_u64 reply = (smc_u64)base << 32;
        if (s->phase != RTK_WAKE_SENT) {
            fault(s, RTK_FAULT_UNEXPECTED);
            return;
        }
        s->endpoints[base] |= bits;
        reply |= (msg & EPMAP_LAST) ? EPMAP_LAST : EPMAP_REPLY_MORE;
        emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_EPMAP, reply));
        if (!(msg & EPMAP_LAST))
            return;
        s->flags |= RTK_F_EPMAP;
        if (!rtk_has_endpoint(s, SMC_ENDPOINT)) {
            fault(s, RTK_FAULT_NO_SMC_EP);
            return;
        }
        /* Start the system endpoints the firmware announced ("without starting these
         * RTKit refuses to boot"); management is started by default. */
        for (ep = 1; ep < SMC_ENDPOINT; ep++) {
            if (!rtk_has_endpoint(s, ep))
                continue;
            if (ep == RTK_EP_CRASHLOG || ep == RTK_EP_SYSLOG || ep == RTK_EP_DEBUG ||
                ep == RTK_EP_IOREPORT || ep == RTK_EP_OSLOG || ep == RTK_EP_TRACEKIT)
                emit(out, RTK_EP_MGMT,
                     rtk_mgmt(RTK_MGMT_STARTEP, ((smc_u64)ep << 32) | STARTEP_FLAG));
        }
        return;
    }
    case RTK_MGMT_IOP_PWR_ACK:
        s->iop_state = PWR_STATE(msg);
        if (s->phase == RTK_WAKE_SENT && (s->iop_state & 0xffu) == RTK_PWR_ON) {
            if (!(s->flags & RTK_F_EPMAP)) {
                /* IOP ON without a completed HELLO/EPMAP (wake review D3): abort. Asahi
                 * apple_rtkit_boot waits for the EPMAP completion and fails with -ETIME
                 * (rtkit.c:827-829); m1n1 rtkit_boot requires HELLO first (rtkit.c:740-756).
                 * Neither sends AP ON / STARTEP / INITIALIZE here; neither do we. */
                s->flags |= RTK_F_NO_HELLO;
                fault(s, RTK_FAULT_NO_EPMAP);
                return;
            }
            s->phase = RTK_AP_ON_SENT;
            emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_SET_AP_PWR, RTK_PWR_ON));
        } else if (s->phase == RTK_QUIESCE_IOP && (s->iop_state & 0xffu) == RTK_PWR_QUIESCED) {
            s->phase = RTK_QUIESCED;
        } else if (s->phase != RTK_WAKE_SENT && s->phase != RTK_QUIESCE_IOP) {
            s->flags |= RTK_F_UNKNOWN_MSG;
            s->unknown_msgs++;
        }
        return;
    case RTK_MGMT_SET_AP_PWR:
        s->ap_state = PWR_STATE(msg);
        if (s->phase == RTK_AP_ON_SENT && (s->ap_state & 0xffu) == RTK_PWR_ON) {
            start_smc(s, out);
        } else if (s->phase == RTK_QUIESCE_AP && (s->ap_state & 0xffu) == RTK_PWR_QUIESCED) {
            s->phase = RTK_QUIESCE_IOP;
            emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_SET_IOP_PWR, RTK_PWR_QUIESCED));
        } else {
            s->flags |= RTK_F_UNKNOWN_MSG;
            s->unknown_msgs++;
        }
        return;
    default:
        s->flags |= RTK_F_UNKNOWN_MSG;
        s->unknown_msgs++;
        return;
    }
}

/* IOP-provided buffers are accepted only inside SRAM (Asahi apple_smc_rtkit_shmem_setup);
 * nothing is replied for a mapped buffer. Requests for AP memory are refused silently, as
 * Asahi does for the SMC. */
static void buffer_request(struct rtk_state *s, smc_u64 iova, smc_u64 size, smc_u32 flag)
{
    if (iova && in_sram(s, iova, size ? size : 1))
        s->flags |= flag;
    else
        s->flags |= RTK_F_AP_BUFFER_REFUSED;
}

static void system_rx(struct rtk_state *s, smc_u8 ep, smc_u64 msg, struct rtk_out *out)
{
    switch (ep) {
    case RTK_EP_CRASHLOG:
        if (SYS_TYPE(msg) != CRASHLOG_CRASH) {
            s->unknown_msgs++;
            return;
        }
        if (!s->crashlog_iova) {
            /* First CRASH-type message is the buffer request; any later one is a crash. */
            /* Asahi keys crash detection on an accepted buffer: a refused request may be
             * repeated and is not a crash. */
            buffer_request(s, BUF_IOVA(msg), BUF_SIZE(msg), RTK_F_CRASHLOG_BUF);
            if (s->flags & RTK_F_CRASHLOG_BUF)
                s->crashlog_iova = BUF_IOVA(msg);
            return;
        }
        /* A crash supersedes any earlier fault: nothing is sent to a crashed SMC. */
        s->phase = RTK_FAULT;
        s->fault = RTK_FAULT_CRASHED;
        return;
    case RTK_EP_SYSLOG:
        if (SYS_TYPE(msg) == BUFFER_REQUEST)
            buffer_request(s, BUF_IOVA(msg), BUF_SIZE(msg), RTK_F_SYSLOG_BUF);
        else if (SYS_TYPE(msg) == SYSLOG_INIT)
            ; /* entry count / size: logs are not read */
        else if (SYS_TYPE(msg) == SYSLOG_LOG) {
            s->syslog_acks++;
            emit(out, RTK_EP_SYSLOG, msg); /* must be acked */
        } else
            s->unknown_msgs++;
        return;
    case RTK_EP_IOREPORT:
        if (SYS_TYPE(msg) == BUFFER_REQUEST)
            buffer_request(s, BUF_IOVA(msg), BUF_SIZE(msg), RTK_F_IOREPORT_BUF);
        else if (SYS_TYPE(msg) == 0x8u || SYS_TYPE(msg) == 0xcu) {
            s->ioreport_acks++;
            emit(out, RTK_EP_IOREPORT, msg); /* "must be ACKed or the co-processor will hang" */
        } else
            s->unknown_msgs++;
        return;
    case RTK_EP_OSLOG:
        if (OSLOG_TYPE(msg) == BUFFER_REQUEST)
            buffer_request(s, OSLOG_IOVA(msg), (msg >> 36) & 0xfffffull, RTK_F_OSLOG_BUF);
        else
            s->unknown_msgs++;
        return;
    default:
        s->flags |= RTK_F_UNKNOWN_MSG;
        s->unknown_msgs++;
        return;
    }
}

/* Asahi apple_rtkit_is_running: IOP and AP both ON. */
int rtk_running(const struct rtk_state *s)
{
    return (s->iop_state & 0xffu) == RTK_PWR_ON && (s->ap_state & 0xffu) == RTK_PWR_ON;
}

int rtk_receive(struct rtk_state *s, smc_u8 ep, smc_u64 msg, struct rtk_out *out)
{
    if (s->phase == RTK_FAULT) {
        /* Wake review D1: a fault of the SMC client (or of the handshake) must not stop the
         * RTKit duties. Asahi acks syslog/ioreport with no SMC-state condition (rtkit.c:489,
         * :412-415; "must be ACKed or the co-processor will hang" :411). So: keep echoing,
         * keep recording power acks (needed by the teardown quiesce), answer nothing else.
         * After a crash nothing is sent at all. */
        if (s->fault == RTK_FAULT_CRASHED)
            return 0;
        if (ep == RTK_EP_MGMT) {
            smc_u32 type = rtk_mgmt_type(msg);
            if (type == RTK_MGMT_IOP_PWR_ACK)
                s->iop_state = PWR_STATE(msg);
            else if (type == RTK_MGMT_SET_AP_PWR)
                s->ap_state = PWR_STATE(msg);
            else
                s->unknown_msgs++;
            return 0;
        }
        if (ep < SMC_ENDPOINT)
            system_rx(s, ep, msg, out);
        else
            s->unknown_msgs++;
        return 0;
    }
    if (ep == RTK_EP_MGMT) {
        mgmt_rx(s, msg, out);
        return 0;
    }
    if (ep < SMC_ENDPOINT) {
        system_rx(s, ep, msg, out);
        return 0;
    }
    if (ep != SMC_ENDPOINT) {
        s->flags |= RTK_F_UNKNOWN_MSG;
        s->unknown_msgs++;
        return 0;
    }
    if (s->phase == RTK_INIT_SENT) {
        smc_u32 size = (smc_u32)((msg >> 16) & 0xffu);
        if (!in_sram(s, msg, SMC_SHMEM_SIZE) && smc_msg_id(msg) == SMC_LIVE_PROBE_ID &&
            (msg & 0xff000f00ull) == 0 && (size == 4u || size == 0u) &&
            (msg & 0xffu) != SMC_MSG_NOTIFICATION) {
            /* reply shape: result [7:0], id [15:12], size [23:16], value [63:32]; an SRAM-range
             * address has bits [31:24] set (0x23f.....), so it can never match */
            /* Wake review D2: a late reply to an earlier live probe (READ_KEY "#KEY", id 15)
             * that the firmware answers once 0x20 is started is not the buffer address. */
            s->flags |= RTK_F_STALE_PROBE;
            s->unknown_msgs++;
            return 0;
        }
        if (!in_sram(s, msg, SMC_SHMEM_SIZE)) {
            fault(s, RTK_FAULT_SHMEM);
            return 0;
        }
        s->shmem = msg;
        s->phase = RTK_READY;
        return 0;
    }
    if (s->phase == RTK_READY || s->phase == RTK_QUIESCE_AP) {
        if (smc_reply_is_notification(msg))
            s->notifications++;
        return 1;
    }
    s->flags |= RTK_F_UNKNOWN_MSG;
    s->unknown_msgs++;
    return 0;
}

int rtk_start_quiesce(struct rtk_state *s, struct rtk_out *out)
{
    /* From READY, or from a fault of a session this AP woke while RTKit is still running
     * (Asahi apple_smc_rtkit_shutdown: quiesce if apple_rtkit_is_running, macsmc.c:394-401,
     * registered at :436). Never after a crash. The fault code stays recorded. */
    if (s->phase == RTK_FAULT) {
        if (s->fault == RTK_FAULT_CRASHED || !(s->flags & RTK_F_WOKEN) || !rtk_running(s))
            return 0;
    } else if (s->phase != RTK_READY) {
        return 0;
    }
    s->phase = RTK_QUIESCE_AP;
    emit(out, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_SET_AP_PWR, RTK_PWR_QUIESCED));
    return 1;
}

void rtk_timeout(struct rtk_state *s) { fault(s, RTK_FAULT_TIMEOUT); }
