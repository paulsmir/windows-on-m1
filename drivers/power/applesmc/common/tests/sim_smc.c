/* SPDX-License-Identifier: MIT */
#include "sim_smc.h"
#include <assert.h>
#include <string.h>

void sim_init(struct sim_smc *s, smc_u64 sram_base)
{
    memset(s, 0, sizeof(*s));
    s->sram_base = sram_base;
    s->shmem = sram_base + 0x1000u;
    s->hello = 1;
    s->hello_min = 11;
    s->hello_max = 12;
}

void sim_add_key(struct sim_smc *s, const char *k, const char *type, smc_u8 size, smc_u8 flags,
                 const void *data)
{
    struct sim_key *e = &s->keys[s->nkeys++];
    assert(s->nkeys <= SIM_KEYS && size <= sizeof(e->data));
    e->key = smc_key_from_str(k);
    e->type = smc_key_from_str(type);
    e->size = size;
    e->flags = flags;
    if (data)
        memcpy(e->data, data, size);
}

void sim_push(struct sim_smc *s, smc_u8 ep, smc_u64 msg)
{
    smc_u32 i = (s->i2a_head + s->i2a_count) % SIM_Q;
    assert(s->i2a_count < SIM_Q);
    s->i2a0[i] = msg;
    s->i2a1[i] = ep;
    s->i2a_vis[i] = s->now + s->reply_delay_us;
    s->i2a_count++;
    s->irq++;
}

static struct sim_key *find(struct sim_smc *s, smc_key k)
{
    smc_u32 i;
    for (i = 0; i < s->nkeys; i++)
        if (s->keys[i].key == k)
            return &s->keys[i];
    return 0;
}

static void reply(struct sim_smc *s, smc_u8 id, smc_u8 result, smc_u32 size, smc_u32 value)
{
    smc_u64 m = result | ((smc_u64)id << 12) | ((smc_u64)size << 16) | ((smc_u64)value << 32);
    if (s->drop_next_reply > 0) {
        s->drop_next_reply--;
        s->dropped_reply = m;
        if (s->ndropped < 8)
            s->dropped[s->ndropped++] = m;
        return;
    }
    if (s->inject_before_reply) {
        sim_push(s, SMC_ENDPOINT, s->inject_before_reply);
        s->inject_before_reply = 0;
    }
    sim_push(s, SMC_ENDPOINT, m);
}

static void smc_cmd(struct sim_smc *s, smc_u64 m)
{
    smc_u8 cmd = smc_msg_cmd(m), id = smc_msg_id(m);
    smc_u32 size = smc_msg_size(m), arg = smc_msg_arg(m);
    struct sim_key *k;
    smc_u8 *sh = &s->sram[s->shmem - s->sram_base];
    if (s->require_wake && !s->awake)
        return; /* not live from the AP side */
    if (cmd == SMC_MSG_INITIALIZE) {
        sim_push(s, SMC_ENDPOINT, s->shmem_override ? s->shmem_override : s->shmem);
        return;
    }
    s->smc_commands++;
    if (s->crash_after_commands && (int)s->smc_commands >= s->crash_after_commands) {
        sim_push(s, RTK_EP_CRASHLOG, (1ull << 52));
        return;
    }
    switch (cmd) {
    case SMC_MSG_READ_KEY: {
        smc_u32 v = 0, i;
        k = find(s, arg);
        if (!k || !(k->flags & SMC_KEYFLAG_READ)) {
            reply(s, id, 0x84, 0, 0);
            return;
        }
        if (size != k->size) {
            reply(s, id, 0x85, 0, 0);
            return;
        }
        if (size <= 4)
            for (i = 0; i < size; i++)
                v |= (smc_u32)k->data[i] << (8 * i);
        else
            memcpy(sh, k->data, size);
        reply(s, id, 0, size, v);
        return;
    }
    case SMC_MSG_GET_KEY_INFO:
        k = find(s, arg);
        if (!k) {
            reply(s, id, 0x84, 0, 0);
            return;
        }
        sh[0] = k->size;
        sh[1] = (smc_u8)(k->type >> 24);
        sh[2] = (smc_u8)(k->type >> 16);
        sh[3] = (smc_u8)(k->type >> 8);
        sh[4] = (smc_u8)k->type;
        sh[5] = k->flags;
        reply(s, id, 0, 6, 0);
        return;
    case SMC_MSG_GET_KEY_BY_INDEX:
        /* the name comes back inline, byte-swapped (m1n1 smc.py get_key_by_index) */
        if (arg >= s->nkeys) {
            reply(s, id, 0x84, 0, 0);
            return;
        }
        k = &s->keys[arg];
        reply(s, id, 0, 4, ((k->key & 0xffu) << 24) | ((k->key & 0xff00u) << 8) |
                               ((k->key >> 8) & 0xff00u) | (k->key >> 24));
        return;
    case SMC_MSG_WRITE_KEY:
    case SMC_MSG_RW_KEY:
        k = find(s, arg);
        if (k && arg == smc_key_from_str("NTAP"))
            s->ntap = sh[0];
        reply(s, id, k ? 0 : 0x84, size, 0);
        return;
    default:
        reply(s, id, 0x81, 0, 0);
    }
}

static void mgmt(struct sim_smc *s, smc_u64 m)
{
    smc_u32 type = rtk_mgmt_type(m);
    switch (type) {
    case RTK_MGMT_SET_IOP_PWR:
        if ((m & 0xffffu) == RTK_PWR_INIT) {
            s->awake = 1;
            if (s->hello)
                sim_push(s, RTK_EP_MGMT,
                         rtk_mgmt(RTK_MGMT_HELLO, s->hello_min | ((smc_u64)s->hello_max << 16)));
            else
                sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_IOP_PWR_ACK, RTK_PWR_ON));
        } else if ((m & 0xffffu) == RTK_PWR_QUIESCED) {
            sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_IOP_PWR_ACK, RTK_PWR_QUIESCED));
        }
        return;
    case RTK_MGMT_HELLO_REPLY:
        /* endpoints 0,1,2,4 in base 0 (not last), 0x20 in base 1 (last) */
        sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_EPMAP, 0x17ull));
        return;
    case RTK_MGMT_EPMAP:
        if (m & (1ull << 51)) {
            /* buffer requests inside SRAM, then the IOP power ack */
            sim_push(s, RTK_EP_SYSLOG, (1ull << 52) | (2ull << 44) | (s->sram_base + 0x4000u));
            sim_push(s, RTK_EP_CRASHLOG, (1ull << 52) | (1ull << 44) | (s->sram_base + 0x8000u));
            sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_IOP_PWR_ACK, RTK_PWR_INIT));
        } else {
            sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_EPMAP, (1ull << 51) | (1ull << 32) | 1ull));
        }
        return;
    case RTK_MGMT_SET_AP_PWR:
        sim_push(s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_SET_AP_PWR, m & 0xffffu));
        return;
    default:
        return;
    }
}

static smc_u32 r32(void *ctx, smc_u32 off)
{
    struct sim_smc *s = ctx;
    if (off == SMC_MBOX_I2A_CONTROL)
        return (s->i2a_count && s->i2a_vis[s->i2a_head] <= s->now) ? 0 : SMC_MBOX_EMPTY;
    if (off == SMC_MBOX_A2I_CONTROL) {
        /* m1n1 proxyclient hw/asc.py R_MBOX_CTRL: FIFOCNT 23:20, EMPTY 17, FULL 16,
         * RPTR 15:12, WPTR 11:8, ENABLE 0 */
        smc_u32 cnt = (smc_u32)s->a2i_held + (smc_u32)s->a2i_deferred_n;
        int full = s->a2i_full || (s->a2i_full_until && s->now < s->a2i_full_until);
        return 1u | ((smc_u32)(s->a2i_w & 15u) << 8) | ((smc_u32)(s->a2i_r & 15u) << 12) |
               (full ? SMC_MBOX_FULL : 0u) | (cnt ? 0u : SMC_MBOX_EMPTY) | (cnt << 20);
    }
    assert(!"unexpected read32");
    return 0;
}

static smc_u64 r64(void *ctx, smc_u32 off)
{
    struct sim_smc *s = ctx;
    smc_u64 v;
    if (off == SMC_MBOX_I2A_RECV0)
        return s->i2a0[s->i2a_head];
    assert(off == SMC_MBOX_I2A_RECV1);
    v = s->i2a1[s->i2a_head];
    s->i2a_head = (s->i2a_head + 1) % SIM_Q;
    s->i2a_count--;
    return v;
}

static void w64(void *ctx, smc_u32 off, smc_u64 v)
{
    struct sim_smc *s = ctx;
    if (off == SMC_MBOX_A2I_SEND0) {
        s->pending_send0 = v;
        s->now += s->preempt_on_write_us;
        s->preempt_on_write_us = 0;
        return;
    }
    assert(off == SMC_MBOX_A2I_SEND1);
    assert(s->nlog < SIM_LOG);
    s->log[s->nlog].ep = (smc_u8)v;
    s->log[s->nlog].msg = s->pending_send0;
    s->nlog++;
    s->a2i_w++;
    if (s->a2i_held && !(s->a2i_defer && v == SMC_ENDPOINT && !s->a2i_hold)) {
        s->a2i_held = 0; /* model: a later write means the IOP drained A2I (one-deep hold) */
        s->a2i_r++;      /* the held message is taken and dropped */
    }
    if (s->mute) {
        s->a2i_r++;
        return;
    }
    if (s->a2i_hold && v == SMC_ENDPOINT) {
        s->a2i_hold = 0;
        s->a2i_held = 1;
        return;
    }
    if (s->a2i_defer && v == SMC_ENDPOINT) {
        s->a2i_defer = 0;
        s->a2i_deferred = s->pending_send0;
        s->a2i_deferred_n = 1;
        return;
    }
    s->a2i_r++;
    if (v == RTK_EP_MGMT)
        mgmt(s, s->pending_send0);
    else if (v == SMC_ENDPOINT)
        smc_cmd(s, s->pending_send0);
}

static void shmem_read(void *ctx, smc_u64 pa, smc_u8 *buf, smc_u32 len)
{
    struct sim_smc *s = ctx;
    assert(pa >= s->sram_base && pa - s->sram_base + len <= sizeof(s->sram));
    memcpy(buf, &s->sram[pa - s->sram_base], len);
}

static smc_u64 now_us(void *ctx) { return ((struct sim_smc *)ctx)->now; }
static smc_u32 irq_count(void *ctx) { return ((struct sim_smc *)ctx)->irq; }
static void stall(void *ctx, smc_u32 us)
{
    struct sim_smc *s = ctx;
    s->now += us + s->preempt_us;
    s->preempt_us = 0;
    if (s->a2i_held && s->a2i_take_held_at && s->now >= s->a2i_take_held_at) {
        s->a2i_held = 0;
        s->a2i_r++;
        s->a2i_take_held_at = 0;
    }
    if (s->a2i_deferred_n) {
        if (s->a2i_held) {
            s->a2i_held = 0;
            s->a2i_r++; /* FIFO order: the held one first, dropped */
        }
        s->a2i_deferred_n = 0;
        s->a2i_r++;
        smc_cmd(s, s->a2i_deferred);
    }
}

void sim_platform(struct sim_smc *s, struct smc_platform *p)
{
    p->ctx = s;
    p->read32 = r32;
    p->read64 = r64;
    p->write64 = w64;
    p->shmem_read = shmem_read;
    p->now_us = now_us;
    p->stall_us = stall;
    p->irq_count = irq_count;
    p->recv = 0; /* direct FIFO reads; interrupt-mode tests install their own */
}

void sim_battery_keys(struct sim_smc *s, int layout27, int on_ac, int charging)
{
    smc_u8 R = SMC_KEYFLAG_READ, RW = SMC_KEYFLAG_READ | SMC_KEYFLAG_WRITE;
    smc_u16 b0av = 12450, b0dc = 4380, b0fc = 4200, rm = 2100, b0at = 3031, b0ct = 123;
    smc_u16 te = 300, tf = 0xffff, bitv = 9000, b0rm_wire;
    smc_s16 b0ac = charging ? 1500 : -800;
    smc_s32 b0ap = charging ? 18000 : -9960;
    smc_u8 buic = 50, cells = 3, zero = 0, one = 1, chce = (smc_u8)on_ac;
    smc_u32 chis = on_ac ? 1u : 0u, zero32 = 0, acst = 6;
    smc_u64 chnc = 0;
    smc_u8 key_count[4] = { 0, 0, 0x05, 0x00 };
    b0rm_wire = layout27 ? rm : (smc_u16)((rm >> 8) | (rm << 8));
    sim_add_key(s, "#KEY", "ui32", 4, R, key_count);
    sim_add_key(s, "B0AV", "ui16", 2, R, &b0av);
    sim_add_key(s, "B0AC", "si16", 2, R, &b0ac);
    sim_add_key(s, "B0AP", "si32", 4, R, &b0ap);
    sim_add_key(s, "BUIC", "ui8 ", 1, R, &buic);
    sim_add_key(s, "B0RM", "ui16", 2, R, &b0rm_wire);
    sim_add_key(s, "B0FC", "ui16", 2, R, &b0fc);
    sim_add_key(s, "B0DC", "ui16", 2, R, &b0dc);
    sim_add_key(s, "B0AT", "ui16", 2, R, &b0at);
    sim_add_key(s, "B0CT", "ui16", 2, R, &b0ct);
    sim_add_key(s, "B0TE", "ui16", 2, R, &te);
    sim_add_key(s, "B0TF", "ui16", 2, R, &tf);
    sim_add_key(s, "BNCB", "ui8 ", 1, R, &cells);
    sim_add_key(s, "BITV", "ui16", 2, R, &bitv);
    sim_add_key(s, "BBAD", "flag", 1, R, &zero);
    sim_add_key(s, "BSFC", "flag", 1, R, &zero);
    if (layout27)
        sim_add_key(s, "BCF0", "ui8 ", 1, R, &zero);
    else
        sim_add_key(s, "BCF0", "ui32", 4, R, &zero32);
    sim_add_key(s, "CHCE", "flag", 1, R, &chce);
    sim_add_key(s, "CHCC", "flag", 1, R, &chce);
    sim_add_key(s, "CHIS", "ui32", 4, R, &chis);
    sim_add_key(s, "CHNC", "hex_", 8, R, &chnc);
    sim_add_key(s, "CH0R", "hex_", 4, R, &zero32);
    sim_add_key(s, "ACSt", "hex_", 4, R, &acst);
    sim_add_key(s, "ACPW", "ui32", 4, R, &zero32);
    sim_add_key(s, "CHWA", "flag", 1, RW, &zero);
    sim_add_key(s, "CHSC", "flag", 1, R, &chce);
    sim_add_key(s, "NTAP", "flag", 1, SMC_KEYFLAG_WRITE, &zero);
    sim_add_key(s, "MBSE", "ch8*", 4, SMC_KEYFLAG_WRITE | SMC_KEYFLAG_FUNCTION, 0);
    (void)one;
}
