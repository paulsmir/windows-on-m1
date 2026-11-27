/* SPDX-License-Identifier: MIT */
/* Polled SMC client; see smc_client.h for sources. */
#include "smc_client.h"
#include "smc_value.h"

#define SMC_DEFAULT_TIMEOUT_US 500000u /* Asahi SMC_TIMEOUT_MS */
#define SMC_POLL_STALL_US 20u
#define SMC_MAX_CONSECUTIVE_TIMEOUTS 3u
#define SMC_LATE_DRAIN_MAX 32u /* messages examined after the deadline (I2A FIFO depth order) */
#define SMC_KEY_COUNT_KEY SMC_KEY4('#', 'K', 'E', 'Y')

static smc_u64 now(struct smc_client *c) { return c->p.now_us(c->p.ctx); }

static int mbox_send(struct smc_client *c, smc_u8 ep, smc_u64 msg, smc_u64 deadline)
{
    smc_u64 t0 = 0;
    c->last_full_wait_us = 0;
    while (c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL) & SMC_MBOX_FULL) {
        smc_u64 t = now(c);
        c->stats.mbox_full++;
        if (!t0)
            t0 = t ? t : 1u;
        c->last_full_wait_us = t - t0 > 0xffffffffull ? 0xffffffffu : (smc_u32)(t - t0);
        if (t >= deadline)
            return 0;
        c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    if (t0) {
        smc_u64 t = now(c);
        c->last_full_wait_us = t - t0 > 0xffffffffull ? 0xffffffffu : (smc_u32)(t - t0);
    }
    c->p.write64(c->p.ctx, SMC_MBOX_A2I_SEND0, msg);
    c->p.write64(c->p.ctx, SMC_MBOX_A2I_SEND1, ep);
    if (ep == RTK_EP_MGMT)
        c->stats.sent_mgmt++;
    else if (ep == SMC_ENDPOINT)
        c->stats.sent_smc++;
    else
        c->stats.sent_system++;
    return 1;
}

static int flush_out(struct smc_client *c, const struct rtk_out *o, smc_u64 deadline)
{
    smc_u32 i;
    for (i = 0; i < o->count; i++)
        if (!mbox_send(c, o->m[i].ep, o->m[i].msg, deadline))
            return 0;
    return 1;
}

static void push_event(struct smc_client *c, smc_u32 id)
{
    c->stats.notifications++;
    if (c->ev_count == SMC_EVENT_RING) {
        c->stats.events_dropped++;
        c->ev_head = (c->ev_head + 1u) % SMC_EVENT_RING;
        c->ev_count--;
    }
    c->ev[(c->ev_head + c->ev_count) % SMC_EVENT_RING] = id;
    c->ev_count++;
}

/* Receives and dispatches one message; returns 1 if one was received. */
static int pump_one(struct smc_client *c, smc_u64 deadline)
{
    struct rtk_out o;
    smc_u64 m0;
    smc_u64 m1;
    if (c->p.recv) {
        if (!c->p.recv(c->p.ctx, &m0, &m1))
            return 0;
        m1 &= 0xffffffffull;
    } else {
        if (c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL) & SMC_MBOX_EMPTY)
            return 0;
        m0 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV0);
        m1 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV1) & 0xffffffffull;
    }
    c->stats.received++;
    o.count = 0;
    if (m1 >= 0x100u)
        c->stats.mbox_ep_high++; /* Asahi/m1n1 truncate msg1 to u8 */
    if (rtk_receive(&c->rtk, (smc_u8)m1, m0, &o)) {
        if (smc_reply_is_notification(m0))
            push_event(c, (smc_u32)(m0 >> 32));
        else if (c->ids.timed_out & (1u << smc_msg_id(m0))) {
            /* late reply of a timed-out command, wherever it arrives: free its id */
            smc_u8 rid = smc_msg_id(m0);
            c->stats.id_mismatch++;
            c->ids.timed_out = (smc_u16)(c->ids.timed_out & ~(1u << rid));
            smc_id_release(&c->ids, rid);
        } else {
            c->reply = m0;
            c->reply_valid = 1;
        }
    }
    if (!flush_out(c, &o, deadline))
        c->stats.send_dropped++;
    return 1;
}

void smc_client_init(struct smc_client *c, const struct smc_platform *p, smc_u64 sram_base,
                     smc_u64 sram_size)
{
    smc_u8 *b = (smc_u8 *)c;
    smc_u32 i;
    for (i = 0; i < sizeof(*c); i++)
        b[i] = 0;
    c->p = *p;
    rtk_init(&c->rtk, sram_base, sram_size);
    c->ids.next = 1; /* id 0 is used by INITIALIZE (Asahi, m1n1) */
    c->policy = &smc_policy_read_only;
    c->cmd_timeout_us = SMC_DEFAULT_TIMEOUT_US;
    c->quiesce_on_fail = 1;
}


static enum smc_status command(struct smc_client *c, smc_u64 msg, smc_u8 id, smc_u64 *reply);

/*
 * Before a session's first command (re-review N1): handle whatever is already waiting.
 *  - A non-notification message on the SMC endpoint is a stale reply of an earlier session; it
 *    would match a reused id (ids restart after smc_client_init), so it is dropped and counted.
 *  - An SMC notification is kept as an event.
 *  - Every other endpoint goes through rtk_receive + flush_out exactly as in pump_one. In live
 *    and idle phases that can only emit the RTKit system acks, which are the received message
 *    echoed unchanged on its own endpoint: SYSLOG_LOG on ep 2, IOREPORT 0x8/0xc on ep 4. That
 *    is Asahi rtkit.c apple_rtkit_syslog_rx_log / apple_rtkit_ioreport_rx ("must be ACKed or
 *    the co-processor will hang") and m1n1 rtkit.c asc_try_send of the received message.
 *    The ack is not an SMC key operation (the SMC is endpoint 0x20).
 *  - An RTKit management message (endpoint 0) is counted and otherwise ignored (re-review N1a).
 *    Before a session's first command no management message belongs to this session: the only
 *    management exchange is this driver's own opt-in wake, which starts after the sweep. So a
 *    waiting HELLO/EPMAP is the late reply of an earlier, abandoned wake. Answering it would
 *    send a management message, which live mode never does. Faulting on it would block every
 *    later attach. m1n1 rtkit.c (strict_shutdown) likewise accepts only power-state acks
 *    outside its own handshake and rejects other management traffic.
 *  - A crash report (crashlog) still goes through rtk_receive and can FAULT the session. The
 *    callers then refuse to continue and keep the fault visible.
 */
#define SMC_SWEEP_MAX 64u
static void sweep_pending(struct smc_client *c, smc_u64 deadline)
{
    smc_u32 n;
    for (n = 0; n < SMC_SWEEP_MAX; n++) {
        struct rtk_out o;
        smc_u64 m0, m1;
        if (c->p.recv) {
            if (!c->p.recv(c->p.ctx, &m0, &m1))
                break;
            m1 &= 0xffffffffull;
        } else {
            if (c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL) & SMC_MBOX_EMPTY)
                break;
            m0 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV0);
            m1 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV1) & 0xffffffffull;
        }
        c->stats.received++;
        if (m1 >= 0x100u)
            c->stats.mbox_ep_high++;
        if ((smc_u8)m1 == SMC_ENDPOINT) {
            if (smc_reply_is_notification(m0))
                push_event(c, (smc_u32)(m0 >> 32));
            else
                c->stats.discarded++;
            continue;
        }
        if ((smc_u8)m1 == RTK_EP_MGMT) {
            c->stats.sweep_mgmt++;
            continue;
        }
        o.count = 0;
        (void)rtk_receive(&c->rtk, (smc_u8)m1, m0, &o);
        if (!flush_out(c, &o, deadline))
            c->stats.send_dropped++;
    }
}

enum smc_status smc_client_attach_live(struct smc_client *c, smc_u32 timeout_us)
{

    smc_u8 b[4];
    smc_u64 reply;
    enum smc_status st;
    smc_u32 saved = c->cmd_timeout_us;
    if (c->rtk.phase != RTK_IDLE)
        return SMC_E_RESULT;
    sweep_pending(c, now(c) + timeout_us);
    if (c->rtk.phase != RTK_IDLE)
        return SMC_E_RESULT; /* a waiting crash report faulted the session: keep it visible */
    c->rtk.phase = RTK_READY; /* let endpoint-0x20 replies through rtk_receive */
    c->rtk.shmem = 0;
    c->ids.outstanding = (smc_u16)(c->ids.outstanding | (1u << SMC_LIVE_PROBE_ID));
    c->cmd_timeout_us = timeout_us;
    st = command(c, smc_msg_read(SMC_LIVE_PROBE_ID, SMC_KEY_COUNT_KEY, 4), SMC_LIVE_PROBE_ID, &reply);
    c->cmd_timeout_us = saved;
    if (st == SMC_OK)
        st = smc_reply_check(reply, SMC_LIVE_PROBE_ID, 4, b, 4);
    if (st != SMC_OK) {
        c->consecutive_timeouts = 0;
        if (c->rtk.phase != RTK_FAULT)
            c->rtk.phase = RTK_IDLE; /* nothing else was sent; a fault stays visible */
        return SMC_E_RESULT;
    }
    c->key_count = ((smc_u32)b[0] << 24) | ((smc_u32)b[1] << 16) | ((smc_u32)b[2] << 8) | b[3];
    c->rtk.flags |= RTK_F_LIVE;
    return SMC_OK;
}

/*
 * Opt-in RTKit wake. Budgets per stage as the references (wake review D4): Asahi waits 1 s for
 * the EPMAP, 1 s for the IOP ack and 1 s for the AP ack (rtkit.c:725-737, :827-838) and 500 ms
 * for the INITIALIZE reply (macsmc.c:45, :452). `stage_us` is the per-stage budget; the
 * deadline restarts at every stage boundary. A failure once RTKit runs (IOP and AP ON) is
 * followed at once by the quiesce, as Asahi's devm action on a failed probe (macsmc.c:436).
 */
enum smc_status smc_client_start(struct smc_client *c, smc_u32 stage_us)
{
    struct rtk_out o;
    smc_u64 deadline = now(c) + stage_us;
    enum rtk_phase seen;
    smc_u32 seen_flags;
    o.count = 0;
    if (c->rtk.phase == RTK_IDLE)
        sweep_pending(c, deadline);
    if (c->rtk.phase != RTK_IDLE)
        return SMC_E_RESULT; /* FAULT (kept) or a session already in progress: send nothing */
    rtk_start_wake(&c->rtk, &o);
    if (!flush_out(c, &o, deadline)) {
        rtk_timeout(&c->rtk);
        return SMC_E_RESULT;
    }
    seen = c->rtk.phase;
    seen_flags = c->rtk.flags & RTK_F_EPMAP;
    while (c->rtk.phase != RTK_READY && c->rtk.phase != RTK_FAULT) {
        if (c->rtk.phase != seen || (c->rtk.flags & RTK_F_EPMAP) != seen_flags) {
            seen = c->rtk.phase;
            seen_flags = c->rtk.flags & RTK_F_EPMAP;
            deadline = now(c) + (seen == RTK_INIT_SENT ? SMC_INIT_BUDGET_US : stage_us);
        }
        if (now(c) >= deadline) {
            rtk_timeout(&c->rtk);
            break;
        }
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    if (c->rtk.phase == RTK_READY)
        return SMC_OK;
    if (c->quiesce_on_fail && rtk_running(&c->rtk))
        (void)smc_client_quiesce(c, SMC_QUIESCE_ACK_US);
    return SMC_E_RESULT;
}

void smc_client_service(struct smc_client *c, smc_u32 budget)
{
    smc_u64 deadline = now(c) + c->cmd_timeout_us;
    while (budget-- && pump_one(c, deadline))
        ;
}

int smc_client_pop_event(struct smc_client *c, smc_u32 *id)
{
    if (!c->ev_count)
        return 0;
    *id = c->ev[c->ev_head];
    c->ev_head = (c->ev_head + 1u) % SMC_EVENT_RING;
    c->ev_count--;
    return 1;
}

static int command_allowed(smc_u64 msg)
{
    smc_u8 cmd = smc_msg_cmd(msg);
    /* Allow-list (v1 is read-only); a builder's 0 for invalid arguments is refused too. */
    return msg != 0 && (cmd == SMC_MSG_READ_KEY || cmd == SMC_MSG_GET_KEY_INFO ||
                        cmd == SMC_MSG_GET_KEY_BY_INDEX);
}

/* Sends one SMC command and waits for the reply carrying its id. The id is released on every
 * path except a time-out; a timed-out id is released when its late reply arrives. */
static smc_u32 irq_count(struct smc_client *c)
{
    return c->p.irq_count ? c->p.irq_count(c->p.ctx) : 0u;
}

static smc_u32 tx_total(const struct smc_client *c)
{
    return c->stats.sent_mgmt + c->stats.sent_system + c->stats.sent_smc;
}

/* EXP2981: what the mailbox looked like around a timed-out command (one record per timeout). */
struct cmd_trace {
    smc_u64 t_send;
    smc_u32 a2i_before, a2i_after, tx0, rx0, irq0, late;
    smc_u32 write_us, full_wait_us;
    smc_u8 written;
};

static smc_u32 us32(smc_u64 v) { return v > 0xffffffffull ? 0xffffffffu : (smc_u32)v; }

static void record_timeout(struct smc_client *c, smc_u64 msg, const struct cmd_trace *t)
{
    struct smc_timeout_record *r;
    smc_u32 seq = c->stats.timeouts; /* already counted */
    smc_u64 el = now(c) - t->t_send;
    r = &c->to_rec[(seq - 1u) % SMC_TIMEOUT_RECORDS];
    r->seq = seq;
    r->elapsed_us = el > 0xffffffffull ? 0xffffffffu : (smc_u32)el;
    r->msg_type = (smc_u8)(msg & 0xffu);
    /* the key is the message argument, first character in the top byte (smc_key_from_str) */
    r->key_class = r->msg_type == SMC_MSG_READ_KEY ? (smc_u8)(msg >> 56) : 0u;
    r->tx_written = t->written;
    r->outcome = SMC_TO_NOT_RETRIED;
    r->a2i_before = t->a2i_before;
    r->a2i_after = t->a2i_after;
    r->a2i_at_timeout = c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL);
    r->i2a_at_timeout = c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL);
    r->tx_total = t->tx0;
    r->rx_total = t->rx0;
    r->rx_since_send = c->stats.received - t->rx0;
    r->irq_since_send = irq_count(c) - t->irq0;
    r->late_drained = t->late;
    r->write_us = t->write_us;
    r->full_wait_us = t->full_wait_us;
    r->a2i_prev_ok = c->ok_a2i;
    r->i2a_prev_ok = c->ok_i2a;
    r->prev_ok_age_us = c->ok_t ? us32(t->t_send - c->ok_t) : 0xffffffffu;
    r->probe_a2i = r->probe_i2a = r->probe_delay_us = 0;
    r->retry_a2i_before = r->retry_a2i_after = r->retry_i2a_after = 0;
    r->retry_write_us = r->retry_full_wait_us = 0;
    r->retry_a2i_reply = r->retry_i2a_reply = r->retry_reply_us = 0;
    r->send_us = t->t_send;
    r->retry_offset_us = 0;
    r->key = r->msg_type == SMC_MSG_READ_KEY ? (smc_u32)(msg >> 32) : 0u;
    r->caller = c->caller;
    /* "absent": the SMC took our message (A2I empty, we are the only sender) and never answered;
     * anything else is our message not taken: a send-side defect */
    if (t->written && (r->a2i_at_timeout & SMC_MBOX_EMPTY))
        c->stats.timeouts_absent++;
    else
        c->stats.timeouts_tx++;
}

static enum smc_status command(struct smc_client *c, smc_u64 msg, smc_u8 id, smc_u64 *reply)
{
    smc_u64 deadline;
    struct cmd_trace t;
    c->last_timed_out = 0;
    if (c->rtk.phase != RTK_READY || !command_allowed(msg)) {
        smc_id_release(&c->ids, id);
        return c->rtk.phase != RTK_READY ? SMC_E_RESULT : SMC_E_POLICY;
    }
    deadline = now(c) + c->cmd_timeout_us;
    c->reply_valid = 0;
    c->stats.commands++;
    t.t_send = now(c);
    t.late = 0;
    t.tx0 = tx_total(c);
    t.rx0 = c->stats.received;
    t.irq0 = irq_count(c);
    t.a2i_before = c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL);
    t.written = (smc_u8)mbox_send(c, (smc_u8)SMC_ENDPOINT, msg, deadline);
    t.write_us = us32(now(c) - t.t_send);
    t.full_wait_us = c->last_full_wait_us;
    /* 0.1.0.23 (EXP2995 V1): the SMC's window starts when our message is in A2I. The deadline
     * above only bounds the wait for a not-FULL A2I; a thread descheduled before the write
     * must not spend the reply budget. */
    if (t.written)
        deadline = now(c) + c->cmd_timeout_us;
    t.a2i_after = t.written ? c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL) : t.a2i_before;
    c->last_cmd_t_send = t.t_send;
    c->last_cmd.a2i_before = t.a2i_before;
    c->last_cmd.a2i_after = t.a2i_after;
    c->last_cmd.i2a_after = c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL);
    c->last_cmd.write_us = t.write_us;
    c->last_cmd.full_wait_us = t.full_wait_us;
    c->last_cmd.a2i_reply = c->last_cmd.i2a_reply = c->last_cmd.reply_us = 0;
    if (!t.written)
        goto timeout;
    for (;;) {
        if (c->rtk.phase == RTK_FAULT) {
            smc_id_release(&c->ids, id);
            return SMC_E_RESULT;
        }
        if (c->reply_valid) {
            smc_u8 rid = smc_msg_id(c->reply);
            c->reply_valid = 0;
            if (rid == id) {
                smc_u64 tr = now(c);
                c->last_cmd.a2i_reply = c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL);
                c->last_cmd.i2a_reply = c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL);
                c->last_cmd.reply_us = us32(tr - t.t_send);
                if (!c->last_cmd.reply_us)
                    c->last_cmd.reply_us = 1u; /* 0 means "no reply" on the wire */
                c->ok_a2i = t.a2i_after;
                c->ok_i2a = c->last_cmd.i2a_reply;
                c->ok_t = tr ? tr : 1u;
                *reply = c->reply;
                smc_id_release(&c->ids, id);
                c->consecutive_timeouts = 0;
                return SMC_OK;
            }
            /* late reply of a timed-out command: its id becomes reusable now */
            c->stats.id_mismatch++;
            if (c->ids.timed_out & (1u << rid)) {
                c->ids.timed_out = (smc_u16)(c->ids.timed_out & ~(1u << rid));
                smc_id_release(&c->ids, rid);
            }
        }
        if (now(c) >= deadline) {
            /* EXP2967: the polling thread can be descheduled past the deadline while the reply
             * already waits in the FIFO. Drain what is there (bounded) before calling it a
             * timeout; an empty FIFO after the deadline is a timeout as before. */
            if (t.late++ >= SMC_LATE_DRAIN_MAX || !pump_one(c, deadline))
                goto timeout;
            continue;
        }
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
timeout:
    /* The id stays outstanding so a late reply can never match a new command. */
    c->ids.timed_out = (smc_u16)(c->ids.timed_out | (1u << id));
    c->stats.timeouts++;
    c->last_timed_out = 1;
    record_timeout(c, msg, &t);
    if (++c->consecutive_timeouts >= SMC_MAX_CONSECUTIVE_TIMEOUTS)
        rtk_timeout(&c->rtk);
    return SMC_E_RESULT;
}

/* No free id means 16 replies never came back: the session is not trustworthy. */
static int alloc_id(struct smc_client *c, smc_u8 *id)
{
    if (smc_id_alloc(&c->ids, id))
        return 1;
    rtk_timeout(&c->rtk);
    return 0;
}

enum smc_status smc_client_read(struct smc_client *c, smc_key key, smc_u8 *buf, smc_u32 size)
{
    smc_u8 id;
    smc_u64 msg, reply;
    enum smc_status st;
    if (!buf || !size || size > SMC_MAX_DATA)
        return SMC_E_INVAL;
    if (size > 4 && !c->rtk.shmem)
        return SMC_E_INVAL; /* live mode: no shared buffer */
    if (!alloc_id(c, &id))
        return SMC_E_ID;
    msg = smc_msg_read(id, key, size);
    st = command(c, msg, id, &reply);
    if (st != SMC_OK && c->last_timed_out && c->rtk.phase == RTK_READY) {
        /* EXP2981: one retry of a READ (idempotent) with a new id. The timed-out id stays
         * outstanding, so its late reply is counted (id_mismatch) and can never be taken as
         * the answer to this one. Writes and other commands are never retried. */
        smc_u32 first = c->stats.timeouts;
        struct smc_timeout_record *r1 = &c->to_rec[(first - 1u) % SMC_TIMEOUT_RECORDS];
        smc_u64 tp = now(c);
        /* 0.1.0.22 (EXP2995): look at both mailbox sides once more before writing the retry,
         * without draining anything: is the original still in A2I (FIFOCNT), did a late reply
         * appear in I2A. */
        while (now(c) - tp < SMC_RETRY_PROBE_US)
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
        r1->probe_a2i = c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL);
        r1->probe_i2a = c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL);
        r1->probe_delay_us = us32(now(c) - tp);
        if (!alloc_id(c, &id)) {
            st = SMC_E_ID;
        } else {
            msg = smc_msg_read(id, key, size);
            st = command(c, msg, id, &reply);
            r1->retry_a2i_before = c->last_cmd.a2i_before;
            r1->retry_a2i_after = c->last_cmd.a2i_after;
            r1->retry_i2a_after = c->last_cmd.i2a_after;
            r1->retry_write_us = c->last_cmd.write_us;
            r1->retry_full_wait_us = c->last_cmd.full_wait_us;
            r1->retry_a2i_reply = c->last_cmd.a2i_reply;
            r1->retry_i2a_reply = c->last_cmd.i2a_reply;
            r1->retry_reply_us = c->last_cmd.reply_us;
            r1->retry_offset_us = us32(c->last_cmd_t_send - r1->send_us);
        }
        if (c->last_timed_out)
            c->to_rec[(c->stats.timeouts - 1u) % SMC_TIMEOUT_RECORDS].outcome = SMC_TO_IS_RETRY;
        if (r1->seq == first) {
            r1->outcome = st == SMC_OK ? SMC_TO_RETRY_OK : SMC_TO_RETRY_FAILED;
        }
        if (st == SMC_OK)
            c->stats.retries_ok++;
        else
            c->stats.retries_failed++;
    }
    if (st != SMC_OK)
        goto out;
    st = smc_reply_check(reply, id, size, buf, size);
    if (st == SMC_OK && size > 4)
        c->p.shmem_read(c->p.ctx, c->rtk.shmem, buf, size);
    if (st != SMC_OK) {
        struct smc_reply r;
        smc_reply_decode(reply, &r);
        if (r.result)
            c->last_result = r.result;
    }
out:
    if (st != SMC_OK)
        c->stats.errors++;
    return st;
}

enum smc_status smc_client_key_info(struct smc_client *c, smc_key key, struct smc_key_info *info)
{
    smc_u8 id, b[6];
    smc_u64 reply;
    enum smc_status st;
    if (!c->rtk.shmem)
        return SMC_E_INVAL; /* key-info lands in the shared buffer */
    if (!alloc_id(c, &id))
        return SMC_E_ID;
    st = command(c, smc_msg_key_info(id, key), id, &reply);
    if (st == SMC_OK)
        st = smc_reply_check(reply, id, 0, 0, 0);
    if (st == SMC_OK) {
        c->p.shmem_read(c->p.ctx, c->rtk.shmem, b, sizeof(b));
        smc_key_info_decode(b, info);
    }
    return st;
}

enum smc_status smc_client_key_count(struct smc_client *c, smc_u32 *count)
{
    smc_u8 b[4];
    enum smc_status st = smc_client_read(c, SMC_KEY_COUNT_KEY, b, 4);
    if (st == SMC_OK) /* #KEY is big-endian (Asahi be32_to_cpu) */
        *count = ((smc_u32)b[0] << 24) | ((smc_u32)b[1] << 16) | ((smc_u32)b[2] << 8) | b[3];
    return st;
}

enum smc_status smc_client_key_by_index(struct smc_client *c, smc_u32 index, smc_key *key)
{
    smc_u8 id;
    smc_u64 reply;
    struct smc_reply r;
    enum smc_status st;
    if (!key)
        return SMC_E_INVAL;
    if (!alloc_id(c, &id))
        return SMC_E_ID;
    st = command(c, smc_msg_key_by_index(id, index), id, &reply);
    if (st == SMC_OK) {
        smc_reply_decode(reply, &r);
        if (r.result) {
            c->last_result = r.result;
            st = SMC_E_RESULT;
        } else {
            *key = smc_key_from_index_reply(r.value);
        }
    }
    if (st != SMC_OK)
        c->stats.errors++;
    return st;
}

/* AP QUIESCED then IOP QUIESCED, `ack_us` for each ack (Asahi apple_rtkit_quiesce: 1 s per
 * ack, rtkit.c:896-918). Only a session this AP woke (live mode: never); allowed from READY and
 * from a non-crash fault while RTKit runs (wake review D1). */
enum smc_status smc_client_quiesce(struct smc_client *c, smc_u32 ack_us)
{
    struct rtk_out o;
    smc_u64 deadline = now(c) + ack_us;
    enum rtk_phase seen;
    o.count = 0;
    if (!(c->rtk.flags & RTK_F_WOKEN))
        return SMC_OK; /* never quiesce a session this AP did not wake (live mode) */
    if (c->rtk.phase == RTK_QUIESCED)
        return SMC_OK;
    if (!rtk_start_quiesce(&c->rtk, &o))
        return SMC_E_RESULT;
    if (!flush_out(c, &o, deadline))
        return SMC_E_RESULT;
    seen = c->rtk.phase;
    while (c->rtk.phase != RTK_QUIESCED && c->rtk.phase != RTK_FAULT) {
        if (c->rtk.phase != seen) {
            seen = c->rtk.phase;
            deadline = now(c) + ack_us;
        }
        if (now(c) >= deadline)
            return SMC_E_RESULT;
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    return c->rtk.phase == RTK_QUIESCED ? SMC_OK : SMC_E_RESULT;
}

/* Live mode: no key-info. A key is usable when a read of the table size succeeds (the SMC
 * refuses a wrong size); BCF0 tries 1 then 4 bytes; keys wider than 4 bytes are not usable. */
/* A probe read: a failure is counted as a probe miss (not a runtime error) and its SMC result
 * is kept for the per-key report. */
static enum smc_status probe_read(struct smc_client *c, smc_u32 k, smc_u8 *b, smc_u32 size)
{
    smc_u32 errors = c->stats.errors;
    enum smc_status st;
    c->last_result = 0;
    st = smc_client_read(c, smc_bkey_table[k].key, b, size);
    if (st != SMC_OK) {
        c->stats.probe_misses += c->stats.errors - errors;
        c->stats.errors = errors;
        c->kinfo[k].result = c->last_result;
    }
    return st;
}

static enum smc_status probe_battery_live(struct smc_client *c)
{
    smc_u32 k;
    smc_u8 b[4];
    for (k = 0; k < SMC_BK_COUNT; k++) {
        const struct smc_bkey_desc *d = &smc_bkey_table[k];
        c->stats.keys_checked++;
        c->kinfo[k].verdict = SMC_KV_LIVE_FAIL;
        if (d->size > 4)
            continue;
        if (d->size == 0) {
            if (probe_read(c, k, b, 1) == SMC_OK)
                c->bcf0_size = 1;
            else if (c->rtk.phase == RTK_READY && probe_read(c, k, b, 4) == SMC_OK)
                c->bcf0_size = 4;
        } else if (probe_read(c, k, b, d->size) != SMC_OK) {
            if (c->rtk.phase != RTK_READY)
                return SMC_E_RESULT;
            continue;
        }
        if (c->rtk.phase != RTK_READY)
            return SMC_E_RESULT;
        if (d->size == 0 && !c->bcf0_size)
            continue;
        c->kinfo[k].verdict = SMC_KV_LIVE_OK;
        c->kinfo[k].size = d->size ? d->size : c->bcf0_size;
        c->battery_usable |= 1u << k;
        c->stats.keys_usable++;
    }
    return SMC_OK;
}

enum smc_status smc_client_probe_battery(struct smc_client *c)
{
    smc_u32 k;
    c->battery_usable = 0;
    c->battery_decl_signed = 0;
    c->bcf0_size = 0;
    for (k = 0; k < SMC_BK_COUNT; k++) {
        c->kinfo[k].type = 0;
        c->kinfo[k].size = c->kinfo[k].flags = c->kinfo[k].result = 0;
        c->kinfo[k].verdict = SMC_KV_UNCHECKED;
    }
    if (smc_client_is_live(c))
        return probe_battery_live(c);
    if (smc_client_key_count(c, &c->key_count) != SMC_OK)
        return SMC_E_RESULT;
    for (k = 0; k < SMC_BK_COUNT; k++) {
        struct smc_key_info info;
        const struct smc_bkey_desc *d = &smc_bkey_table[k];
        int size_ok;
        struct smc_kinfo *ki = &c->kinfo[k];
        c->stats.keys_checked++;
        if (smc_client_key_info(c, d->key, &info) != SMC_OK) {
            if (c->rtk.phase != RTK_READY)
                return SMC_E_RESULT;
            ki->verdict = SMC_KV_ABSENT; /* absent on this firmware */
            continue;
        }
        ki->type = info.type;
        ki->size = info.size;
        ki->flags = info.flags;
        size_ok = d->size ? info.size == d->size : (info.size == 1 || info.size == 4);
        /* BCF0's declared size alone selects the B0RM byte order (Asahi fw_ge_27 comes from
         * GET_KEY_INFO; BCF0 itself need not be readable). */
        if (k == SMC_BK_BCF0 && size_ok)
            c->bcf0_size = info.size;
        /* READ is required. FUNCTION is not a refusal: Asahi reads these keys as they are
         * (BCF0's read is how it enables critical-battery notifications); writes stay refused
         * by the write policy whatever the flags say. */
        if (!(info.flags & SMC_KEYFLAG_READ)) {
            ki->verdict = SMC_KV_NOT_READABLE;
            c->stats.keys_mismatch++;
            continue;
        }
        if (!size_ok) {
            ki->verdict = SMC_KV_SIZE;
            c->stats.keys_mismatch++;
            continue;
        }
        if (!smc_type_is_integer(info.type, d->is_signed)) {
            ki->verdict = SMC_KV_TYPE;
            c->stats.keys_mismatch++;
            continue;
        }
        if ((info.type >> 16) == ((smc_u32)'s' << 8 | 'i'))
            c->battery_decl_signed |= 1u << k;
        ki->verdict = SMC_KV_USABLE;
        c->battery_usable |= 1u << k;
        c->stats.keys_usable++;
    }
    return SMC_OK;
}

enum smc_status smc_client_poll_battery(struct smc_client *c, struct smc_battery_raw *raw)
{
    smc_u32 k;
    smc_u8 buf[8];
    raw->present = 0;
    raw->bcf0_size = c->bcf0_size;
    for (k = 0; k < SMC_BK_COUNT; k++) {
        smc_u32 size;
        if (!((c->battery_usable >> k) & 1u))
            continue;
        size = smc_bkey_table[k].size ? smc_bkey_table[k].size : c->bcf0_size;
        if (smc_client_read(c, smc_bkey_table[k].key, buf, size) == SMC_OK) {
            /* A signed declaration on an unsigned quantity: a negative value is no reading. */
            if (!smc_bkey_table[k].is_signed && ((c->battery_decl_signed >> k) & 1u) &&
                size >= 1 && size <= 8 && (buf[size - 1] & 0x80u))
                c->stats.keys_negative++;
            else
                smc_battery_store(raw, (enum smc_bkey)k, buf, size);
        }
        if (c->rtk.phase != RTK_READY)
            return SMC_E_RESULT;
    }
    return SMC_OK;
}

/* A session this AP woke that is not (yet) quiesced and has not crashed: the driver must keep
 * servicing it and quiesce it at teardown, and must not re-initialise the client over it. */
int smc_client_owns_session(const struct smc_client *c)
{
    return (c->rtk.flags & RTK_F_WOKEN) && c->rtk.phase != RTK_IDLE &&
           c->rtk.phase != RTK_QUIESCED &&
           !(c->rtk.phase == RTK_FAULT && c->rtk.fault == RTK_FAULT_CRASHED);
}

/* Mailbox servicing (acks, drains) is due in READY, during a quiesce, and in any non-crash fault
 * (wake review D1). */
int smc_client_needs_service(const struct smc_client *c)
{
    switch (c->rtk.phase) {
    case RTK_READY:
    case RTK_QUIESCE_AP:
    case RTK_QUIESCE_IOP:
        return 1;
    case RTK_FAULT:
        return c->rtk.fault != RTK_FAULT_CRASHED;
    default:
        return 0;
    }
}

enum smc_status smc_client_bring_up(struct smc_client *c, int allow_wake, smc_u32 live_us,
                                    smc_u32 wake_us, enum smc_bringup *path)
{
    enum smc_status st = smc_client_attach_live(c, live_us);
    if (st == SMC_OK) {
        *path = SMC_BU_LIVE;
        return SMC_OK;
    }
    /* Only "no answer" (phase back to IDLE) may lead to a wake: a fault (a crash report or a
     * stale management message waiting) means the SMC is not cold and must not be re-woken. */
    if (c->rtk.phase != RTK_IDLE) {
        *path = SMC_BU_LIVE_FAULT;
        return SMC_E_RESULT;
    }
    if (!allow_wake) {
        *path = SMC_BU_NO_ANSWER;
        return SMC_E_RESULT;
    }
    st = smc_client_start(c, wake_us);
    *path = st == SMC_OK ? SMC_BU_WOKEN : SMC_BU_WAKE_FAILED;
    return st;
}
