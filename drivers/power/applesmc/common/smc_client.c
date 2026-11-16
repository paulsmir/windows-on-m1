/* SPDX-License-Identifier: MIT */
/* Polled SMC client; see smc_client.h for sources. */
#include "smc_client.h"

#define SMC_DEFAULT_TIMEOUT_US 500000u /* Asahi SMC_TIMEOUT_MS */
#define SMC_POLL_STALL_US 20u
#define SMC_MAX_CONSECUTIVE_TIMEOUTS 3u
#define SMC_KEY_COUNT_KEY SMC_KEY4('#', 'K', 'E', 'Y')

static smc_u64 now(struct smc_client *c) { return c->p.now_us(c->p.ctx); }

static int mbox_send(struct smc_client *c, smc_u8 ep, smc_u64 msg, smc_u64 deadline)
{
    while (c->p.read32(c->p.ctx, SMC_MBOX_A2I_CONTROL) & SMC_MBOX_FULL) {
        c->stats.mbox_full++;
        if (now(c) >= deadline)
            return 0;
        c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    c->p.write64(c->p.ctx, SMC_MBOX_A2I_SEND0, msg);
    c->p.write64(c->p.ctx, SMC_MBOX_A2I_SEND1, ep);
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
    if (c->p.read32(c->p.ctx, SMC_MBOX_I2A_CONTROL) & SMC_MBOX_EMPTY)
        return 0;
    m0 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV0);
    m1 = c->p.read64(c->p.ctx, SMC_MBOX_I2A_RECV1) & 0xffffffffull;
    o.count = 0;
    if (m1 < 0x100u && rtk_receive(&c->rtk, (smc_u8)m1, m0, &o)) {
        if (smc_reply_is_notification(m0))
            push_event(c, (smc_u32)(m0 >> 32));
        else {
            c->reply = m0;
            c->reply_valid = 1;
        }
    }
    flush_out(c, &o, deadline);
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
}

enum smc_status smc_client_start(struct smc_client *c, smc_u32 timeout_us)
{
    struct rtk_out o;
    smc_u64 deadline = now(c) + timeout_us;
    o.count = 0;
    rtk_start_wake(&c->rtk, &o);
    if (!flush_out(c, &o, deadline)) {
        rtk_timeout(&c->rtk);
        return SMC_E_RESULT;
    }
    while (c->rtk.phase != RTK_READY && c->rtk.phase != RTK_FAULT) {
        if (now(c) >= deadline) {
            rtk_timeout(&c->rtk);
            break;
        }
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    return c->rtk.phase == RTK_READY ? SMC_OK : SMC_E_RESULT;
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

/* Sends one SMC command and waits for the reply carrying its id. */
static enum smc_status command(struct smc_client *c, smc_u64 msg, smc_u8 id, smc_u64 *reply)
{
    smc_u64 deadline;
    if (c->rtk.phase != RTK_READY)
        return SMC_E_RESULT;
    if (smc_msg_is_write(msg) && !smc_policy_allows(c->policy, smc_msg_arg(msg)))
        return SMC_E_POLICY; /* defence in depth: builders already refuse */
    deadline = now(c) + c->cmd_timeout_us;
    c->reply_valid = 0;
    c->stats.commands++;
    if (!mbox_send(c, (smc_u8)SMC_ENDPOINT, msg, deadline))
        goto timeout;
    for (;;) {
        if (c->rtk.phase == RTK_FAULT)
            return SMC_E_RESULT;
        if (c->reply_valid) {
            c->reply_valid = 0;
            if (smc_msg_id(c->reply) == id) {
                *reply = c->reply;
                smc_id_release(&c->ids, id);
                c->consecutive_timeouts = 0;
                return SMC_OK;
            }
            c->stats.id_mismatch++; /* late reply of a timed-out command */
        }
        if (now(c) >= deadline)
            goto timeout;
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
timeout:
    /* The id stays outstanding so a late reply can never match a new command. */
    c->stats.timeouts++;
    if (++c->consecutive_timeouts >= SMC_MAX_CONSECUTIVE_TIMEOUTS)
        rtk_timeout(&c->rtk);
    return SMC_E_RESULT;
}

enum smc_status smc_client_read(struct smc_client *c, smc_key key, smc_u8 *buf, smc_u32 size)
{
    smc_u8 id;
    smc_u64 msg, reply;
    enum smc_status st;
    if (!buf || !size || size > SMC_MAX_DATA)
        return SMC_E_INVAL;
    if (!smc_id_alloc(&c->ids, &id))
        return SMC_E_ID;
    msg = smc_msg_read(id, key, size);
    st = command(c, msg, id, &reply);
    if (st != SMC_OK)
        goto out;
    st = smc_reply_check(reply, id, size, buf, size);
    if (st == SMC_OK && size > 4)
        c->p.shmem_read(c->p.ctx, c->rtk.shmem, buf, size);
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
    if (!smc_id_alloc(&c->ids, &id))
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

enum smc_status smc_client_quiesce(struct smc_client *c, smc_u32 timeout_us)
{
    struct rtk_out o;
    smc_u64 deadline = now(c) + timeout_us;
    o.count = 0;
    if (!rtk_start_quiesce(&c->rtk, &o))
        return SMC_E_RESULT;
    if (!flush_out(c, &o, deadline))
        return SMC_E_RESULT;
    while (c->rtk.phase != RTK_QUIESCED && c->rtk.phase != RTK_FAULT) {
        if (now(c) >= deadline)
            return SMC_E_RESULT;
        if (!pump_one(c, deadline))
            c->p.stall_us(c->p.ctx, SMC_POLL_STALL_US);
    }
    return c->rtk.phase == RTK_QUIESCED ? SMC_OK : SMC_E_RESULT;
}

enum smc_status smc_client_probe_battery(struct smc_client *c)
{
    smc_u32 k;
    c->battery_usable = 0;
    c->bcf0_size = 0;
    if (smc_client_key_count(c, &c->key_count) != SMC_OK)
        return SMC_E_RESULT;
    for (k = 0; k < SMC_BK_COUNT; k++) {
        struct smc_key_info info;
        const struct smc_bkey_desc *d = &smc_bkey_table[k];
        int size_ok;
        c->stats.keys_checked++;
        if (smc_client_key_info(c, d->key, &info) != SMC_OK)
            continue; /* absent on this firmware */
        if (c->rtk.phase != RTK_READY)
            return SMC_E_RESULT;
        if (!(info.flags & SMC_KEYFLAG_READ) || (info.flags & SMC_KEYFLAG_FUNCTION)) {
            c->stats.keys_mismatch++;
            continue;
        }
        size_ok = d->size ? info.size == d->size : (info.size == 1 || info.size == 4);
        if (!size_ok) {
            c->stats.keys_mismatch++;
            continue;
        }
        if (k == SMC_BK_BCF0)
            c->bcf0_size = info.size;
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
        if (smc_client_read(c, smc_bkey_table[k].key, buf, size) == SMC_OK)
            smc_battery_store(raw, (enum smc_bkey)k, buf, size);
        if (c->rtk.phase != RTK_READY)
            return SMC_E_RESULT;
    }
    return SMC_OK;
}
