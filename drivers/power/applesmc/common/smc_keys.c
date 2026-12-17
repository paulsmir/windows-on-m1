/* SPDX-License-Identifier: MIT */
/* Read-only SMC key access for a user-mode diagnostic tool (PWR10). See smc_keys.h. */
#include "smc_keys.h"
#include "smc_value.h"

#define S64_MAX_ ((smc_s64)0x7fffffffffffffffLL)
#define S64_MIN_ (-S64_MAX_ - 1)
#define SMC_KEYPATH_COUNT_KEY SMC_KEY4('#', 'K', 'E', 'Y')
#define US_PER_TOKEN (1000000u / SMC_KEY_RATE_PER_S)

int smc_key_read_allowed(smc_key key)
{
    smc_u8 cls = (smc_u8)(key >> 24);
    smc_u32 i;
    if (key == SMC_KEYPATH_COUNT_KEY)
        return 1;
    /* The key must be printable; the class is its first character. */
    for (i = 0; i < 4; i++) {
        smc_u8 ch = (smc_u8)(key >> (8 * i));
        if (ch < 0x20u || ch > 0x7eu)
            return 0;
    }
    return cls == 'T' || cls == 'P' || cls == 'V' || cls == 'I' || cls == 'B';
}

static smc_u32 type_size(smc_u32 type)
{
    switch (type) {
    case SMC_TYPE_UI8:
    case SMC_TYPE_SI8:
    case SMC_TYPE_FLAG:
        return 1;
    case SMC_TYPE_UI16:
    case SMC_TYPE_SI16:
    case SMC_TYPE_SP78:
        return 2;
    case SMC_TYPE_UI32:
    case SMC_TYPE_SI32:
    case SMC_TYPE_FLT:
        return 4;
    case SMC_TYPE_UI64:
    case SMC_TYPE_SI64:
    case SMC_TYPE_IOFT:
        return 8;
    default:
        return 0;
    }
}

enum smc_status smc_decode_milli(smc_u32 type, const smc_u8 *b, smc_u32 size, smc_s64 *milli)
{
    smc_u32 want = type_size(type);
    smc_u64 u;
    smc_s64 s;
    if (!b || !milli || !want)
        return SMC_E_INVAL;
    if (size != want)
        return SMC_E_SIZE;
    switch (type) {
    case SMC_TYPE_FLT: {
        smc_s32 v;
        smc_u32 bits = (smc_u32)b[0] | ((smc_u32)b[1] << 8) | ((smc_u32)b[2] << 16) |
                       ((smc_u32)b[3] << 24);
        if (smc_f32_scaled(bits, 1000, &v) != SMC_OK)
            return SMC_E_INVAL; /* NaN */
        *milli = v;
        return SMC_OK;
    }
    case SMC_TYPE_IOFT: /* unsigned 48.16 fixed point (Asahi macsmc-hwmon) */
        (void)smc_decode_u(b, 8, &u);
        *milli = (smc_s64)((u >> 16) * 1000u + ((u & 0xffffu) * 1000u >> 16));
        return SMC_OK;
    case SMC_TYPE_SP78: /* signed 8.8 fixed point */
        (void)smc_decode_s(b, 2, &s);
        *milli = s * 1000 / 256;
        return SMC_OK;
    case SMC_TYPE_UI8:
    case SMC_TYPE_UI16:
    case SMC_TYPE_UI32:
    case SMC_TYPE_UI64:
    case SMC_TYPE_FLAG:
        (void)smc_decode_u(b, size, &u);
        *milli = u > (smc_u64)(S64_MAX_ / 1000) ? S64_MAX_ : (smc_s64)u * 1000;
        return SMC_OK;
    default: /* signed integers */
        (void)smc_decode_s(b, size, &s);
        *milli = s > S64_MAX_ / 1000 ? S64_MAX_ : s < S64_MIN_ / 1000 ? S64_MIN_ : s * 1000;
        return SMC_OK;
    }
}

void smc_keypath_init(struct smc_keypath *kp, smc_u64 now_us)
{
    smc_u8 *p = (smc_u8 *)kp;
    smc_u32 i;
    for (i = 0; i < sizeof(*kp); i++)
        p[i] = 0;
    kp->last_us = now_us;
    kp->tokens = SMC_KEY_RATE_PER_S;
}

void smc_keypath_set_holdoff(struct smc_keypath *kp, smc_u64 holdoff_us)
{
    kp->holdoff_us = holdoff_us;
}

int smc_keypath_take(struct smc_keypath *kp, smc_u64 now_us, smc_u32 cost)
{
    if (now_us > kp->last_us) {
        smc_u64 elapsed = now_us - kp->last_us + kp->frac_us;
        smc_u64 add = elapsed / US_PER_TOKEN;
        kp->frac_us = (smc_u32)(elapsed % US_PER_TOKEN);
        if (kp->tokens + add >= SMC_KEY_RATE_PER_S) {
            kp->tokens = SMC_KEY_RATE_PER_S;
            kp->frac_us = 0;
        } else {
            kp->tokens += (smc_u32)add;
        }
    }
    kp->last_us = now_us; /* a clock step back never adds tokens */
    if (cost > kp->tokens)
        return 0;
    kp->tokens -= cost;
    return 1;
}

static void zero_resp(struct smc_key_resp *r)
{
    smc_u8 *p = (smc_u8 *)r;
    smc_u32 i;
    for (i = 0; i < sizeof(*r); i++)
        p[i] = 0;
}

static void sent(struct smc_key_resp *r, struct smc_client *c, enum smc_status st)
{
    r->status = st;
    if (st != SMC_OK) {
        r->refusal = SMC_KR_SMC;
        r->result = c->last_result;
    }
}

/* EXP2981 (0.1.0.21): a READ whose one retry got its reply is not a failed request. */
static int unrecovered(const struct smc_client *c, smc_u32 to0, smc_u32 rok0)
{
    return c->stats.timeouts - to0 > c->stats.retries_ok - rok0;
}

void smc_keypath_do(struct smc_keypath *kp, struct smc_client *c, smc_u64 now_us,
                    const struct smc_key_req *q, struct smc_key_resp *r)
{
    smc_u32 cmds0 = c->stats.commands, to0 = c->stats.timeouts, err0 = c->stats.errors, cost = 1;
    smc_u32 rok0 = c->stats.retries_ok;
    int shmem = c->rtk.shmem != 0;
    enum smc_status st;
    zero_resp(r);
    kp->requests++;
    c->last_result = 0;
    if (kp->disabled && kp->holdoff_us && now_us >= kp->resume_us) {
        kp->disabled = 0;
        kp->resumes++;
    }
    if (kp->disabled) {
        r->refusal = SMC_KR_DISABLED;
        goto refused;
    }
    switch (q->op) {
    case SMC_KOP_COUNT:
        cost = c->key_count ? 0 : 1;
        break;
    case SMC_KOP_BY_INDEX:
        if (c->key_count && q->index >= c->key_count) {
            r->refusal = SMC_KR_RANGE;
            goto refused;
        }
        break;
    case SMC_KOP_INFO:
        r->key = q->key;
        if (!shmem) {
            r->refusal = SMC_KR_NO_SHMEM;
            goto refused;
        }
        break;
    case SMC_KOP_READ:
        r->key = q->key;
        if (!smc_key_read_allowed(q->key)) {
            r->refusal = SMC_KR_NOT_ALLOWED;
            goto refused;
        }
        if (!q->size || q->size > SMC_KEY_MAX_DATA || (q->size > 4 && !shmem)) {
            r->refusal = SMC_KR_BAD_SIZE;
            goto refused;
        }
        cost = shmem ? 2 : 1; /* key info first when it exists */
        break;
    default:
        r->refusal = SMC_KR_BAD_OP;
        goto refused;
    }
    if (c->rtk.phase != RTK_READY) {
        r->refusal = SMC_KR_NOT_READY;
        goto refused;
    }
    if (!smc_keypath_take(kp, now_us, cost)) {
        r->refusal = SMC_KR_RATE;
        goto refused;
    }

    switch (q->op) {
    case SMC_KOP_COUNT:
        if (!c->key_count) {
            st = smc_client_key_count(c, &c->key_count);
            sent(r, c, st);
        }
        r->count = c->key_count;
        break;
    case SMC_KOP_BY_INDEX:
        st = smc_client_key_by_index(c, q->index, &r->key);
        sent(r, c, st);
        break;
    case SMC_KOP_INFO: {
        struct smc_key_info info;
        st = smc_client_key_info(c, q->key, &info);
        sent(r, c, st);
        if (st == SMC_OK) {
            r->size = info.size;
            r->type = info.type;
            r->flags = info.flags;
            r->type_source = SMC_TS_KEY_INFO;
        }
        break;
    }
    case SMC_KOP_READ: {
        struct smc_key_info info;
        if (shmem && smc_client_key_info(c, q->key, &info) == SMC_OK) {
            r->type = info.type;
            r->flags = info.flags;
            r->type_source = SMC_TS_KEY_INFO;
        } else if (q->type_hint) {
            r->type = q->type_hint;
            r->type_source = SMC_TS_HINT;
        }
        if (c->rtk.phase != RTK_READY || unrecovered(c, to0, rok0)) {
            sent(r, c, SMC_E_RESULT);
            break;
        }
        c->last_result = 0;
        st = smc_client_read(c, q->key, r->data, q->size);
        sent(r, c, st);
        if (st == SMC_OK) {
            r->size = q->size;
            if (r->type_source != SMC_TS_NONE &&
                smc_decode_milli(r->type, r->data, r->size, &r->milli) == SMC_OK)
                r->decoded = 1;
        }
        break;
    }
    default:
        break;
    }
    kp->commands += c->stats.commands - cmds0;
    kp->smc_errors += c->stats.errors - err0;
    c->stats.errors = err0;
    kp->timeouts += c->stats.timeouts - to0; /* every absent reply, recovered ones included */
    kp->retries_ok += c->stats.retries_ok - rok0;
    if (unrecovered(c, to0, rok0)) {
        /* a request that failed by timeout (its READ retry, if any, failed too): one such
         * request, never three: the battery session must survive */
        kp->disabled = 1;
        if (kp->holdoff_us) {
            kp->resume_us = now_us + kp->holdoff_us;
            kp->holdoffs++;
        }
    }
    return;
refused:
    kp->refused++;
}
