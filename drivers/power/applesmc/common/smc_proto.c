/* SPDX-License-Identifier: MIT */
/* Apple SMC endpoint protocol; see smc_proto.h for sources and attribution. */
#include "smc_proto.h"

#define F_CMD(v) ((smc_u64)((v) & 0xffu))
#define F_ID(v) ((smc_u64)((v) & 0xfu) << 12)
#define F_SIZE(v) ((smc_u64)((v) & 0xffu) << 16)
#define F_WSIZE(v) ((smc_u64)((v) & 0xffu) << 24)
#define F_ARG(v) ((smc_u64)(smc_u32)(v) << 32)

const struct smc_write_policy smc_policy_read_only = { 0, 0 };

static int printable(smc_u8 c) { return c >= 0x20u && c < 0x7fu; }

smc_key smc_key_from_str(const char *s)
{
    smc_key k = 0;
    int i;
    if (!s)
        return 0;
    for (i = 0; i < 4; i++) {
        smc_u8 c = (smc_u8)s[i];
        if (!printable(c))
            return 0;
        k = (k << 8) | c;
    }
    return k;
}

void smc_key_to_str(smc_key key, char out[5])
{
    int i;
    for (i = 0; i < 4; i++) {
        smc_u8 c = (smc_u8)(key >> (24 - 8 * i));
        out[i] = printable(c) ? (char)c : '?';
    }
    out[4] = 0;
}

smc_key smc_key_from_index_reply(smc_u32 v)
{
    return ((v & 0xffu) << 24) | ((v & 0xff00u) << 8) | ((v >> 8) & 0xff00u) | (v >> 24);
}

smc_u64 smc_msg_initialize(smc_u8 id) { return F_CMD(SMC_MSG_INITIALIZE) | F_ID(id); }

smc_u64 smc_msg_read(smc_u8 id, smc_key key, smc_u32 size)
{
    if (size == 0 || size > SMC_MAX_DATA || id > 0xfu)
        return 0;
    return F_CMD(SMC_MSG_READ_KEY) | F_ID(id) | F_SIZE(size) | F_ARG(key);
}

smc_u64 smc_msg_key_info(smc_u8 id, smc_key key)
{
    if (id > 0xfu)
        return 0;
    return F_CMD(SMC_MSG_GET_KEY_INFO) | F_ID(id) | F_ARG(key);
}

smc_u64 smc_msg_key_by_index(smc_u8 id, smc_u32 index)
{
    if (id > 0xfu)
        return 0;
    return F_CMD(SMC_MSG_GET_KEY_BY_INDEX) | F_ID(id) | F_ARG(index);
}

int smc_policy_allows(const struct smc_write_policy *p, smc_key key)
{
    smc_u32 i;
    if (!p || !p->allowed || key == 0)
        return 0;
    for (i = 0; i < p->count; i++)
        if (p->allowed[i] == key)
            return 1;
    return 0;
}

smc_u64 smc_msg_write(const struct smc_write_policy *p, smc_u8 id, smc_key key, smc_u32 size,
                      enum smc_status *status)
{
    enum smc_status st = SMC_OK;
    smc_u64 m = 0;
    if (!smc_policy_allows(p, key))
        st = SMC_E_POLICY;
    else if (size == 0 || size > SMC_MAX_DATA || id > 0xfu)
        st = SMC_E_INVAL;
    else /* WRITE_KEY carries the length in SIZE and 0 in WSIZE (Asahi comment). */
        m = F_CMD(SMC_MSG_WRITE_KEY) | F_ID(id) | F_SIZE(size) | F_ARG(key);
    if (status)
        *status = st;
    return m;
}

smc_u64 smc_msg_rw(const struct smc_write_policy *p, smc_u8 id, smc_key key, smc_u32 wsize,
                   smc_u32 rsize, enum smc_status *status)
{
    enum smc_status st = SMC_OK;
    smc_u64 m = 0;
    if (!smc_policy_allows(p, key))
        st = SMC_E_POLICY;
    else if (!wsize || !rsize || wsize > SMC_MAX_DATA || rsize > SMC_MAX_DATA || id > 0xfu)
        st = SMC_E_INVAL;
    else
        m = F_CMD(SMC_MSG_RW_KEY) | F_ID(id) | F_SIZE(rsize) | F_WSIZE(wsize) | F_ARG(key);
    if (status)
        *status = st;
    return m;
}

void smc_reply_decode(smc_u64 m, struct smc_reply *r)
{
    r->result = (smc_u8)(m & 0xffu);
    r->id = (smc_u8)((m >> 12) & 0xfu);
    /* Asahi reads the reply size from [23:16]; m1n1 smc.c declares [31:16]. Bits [31:24]
     * have not been observed non-zero; use the narrower Asahi field (PWR1 9). */
    r->size = (smc_u16)((m >> 16) & 0xffu);
    r->value = (smc_u32)(m >> 32);
}

enum smc_status smc_reply_check(smc_u64 reply, smc_u8 expected_id, smc_u32 expected_size,
                                smc_u8 *data, smc_u32 data_size)
{
    struct smc_reply r;
    smc_u32 i;
    if (smc_reply_is_notification(reply))
        return SMC_E_NOT_REPLY;
    smc_reply_decode(reply, &r);
    if (r.id != expected_id)
        return SMC_E_ID;
    if (r.result != 0)
        return SMC_E_RESULT;
    if (expected_size && r.size != expected_size)
        return SMC_E_SIZE;
    if (data && expected_size && expected_size <= 4) {
        if (data_size < expected_size)
            return SMC_E_INVAL;
        for (i = 0; i < expected_size; i++)
            data[i] = (smc_u8)(r.value >> (8 * i));
    }
    return SMC_OK;
}

void smc_key_info_decode(const smc_u8 b[6], struct smc_key_info *info)
{
    info->size = b[0];
    info->type = ((smc_u32)b[1] << 24) | ((smc_u32)b[2] << 16) | ((smc_u32)b[3] << 8) | b[4];
    info->flags = b[5];
}

int smc_id_alloc(struct smc_ids *ids, smc_u8 *id)
{
    int n;
    for (n = 0; n < 16; n++) {
        smc_u8 c = (smc_u8)((ids->next + n) & 0xfu);
        if (!(ids->outstanding & (1u << c))) {
            ids->outstanding = (smc_u16)(ids->outstanding | (1u << c));
            ids->next = (smc_u8)((c + 1) & 0xfu);
            *id = c;
            return 1;
        }
    }
    return 0;
}

void smc_id_release(struct smc_ids *ids, smc_u8 id)
{
    ids->outstanding = (smc_u16)(ids->outstanding & ~(1u << (id & 0xfu)));
}
