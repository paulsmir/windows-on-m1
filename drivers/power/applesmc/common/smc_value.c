/* SPDX-License-Identifier: MIT */
#include "smc_value.h"

#define S32_MAX_ 0x7fffffffLL
#define S32_MIN_ (-0x7fffffffLL - 1)

enum smc_status smc_decode_u(const smc_u8 *b, smc_u32 size, smc_u64 *out)
{
    smc_u64 v = 0;
    smc_u32 i;
    if (!b || !out || !(size == 1 || size == 2 || size == 4 || size == 8))
        return SMC_E_INVAL;
    for (i = 0; i < size; i++)
        v |= (smc_u64)b[i] << (8 * i);
    *out = v;
    return SMC_OK;
}

enum smc_status smc_decode_s(const smc_u8 *b, smc_u32 size, smc_s64 *out)
{
    smc_u64 v;
    enum smc_status st = smc_decode_u(b, size, &v);
    if (st != SMC_OK)
        return st;
    if (size < 8 && (v & ((smc_u64)1 << (8 * size - 1))))
        v |= ~(smc_u64)0 << (8 * size);
    *out = (smc_s64)v;
    return SMC_OK;
}

smc_u16 smc_be16(const smc_u8 *b) { return (smc_u16)(((smc_u16)b[0] << 8) | b[1]); }

enum smc_status smc_f32_scaled(smc_u32 bits, smc_s32 scale, smc_s32 *out)
{
    smc_u32 exp_field = (bits >> 23) & 0xffu;
    smc_u64 mant = bits & 0x7fffffu;
    int negative = (bits >> 31) != 0;
    int shift;
    smc_u64 mag;
    smc_u64 limit;
    int s;

    if (!out || scale <= 0)
        return SMC_E_INVAL;
    if (exp_field == 0xffu) {
        if (mant)
            return SMC_E_INVAL; /* NaN */
        *out = negative ? (smc_s32)S32_MIN_ : (smc_s32)S32_MAX_;
        return SMC_OK;
    }
    if (exp_field == 0) {
        /* Zero or subnormal (< 1.2e-38): |value * scale| < 1 for any int32 scale. */
        *out = 0;
        return SMC_OK;
    }
    mant |= 0x800000u;                        /* implicit 1, value = mant * 2^(e-127-23) */
    shift = (int)exp_field - 127 - 23;
    limit = negative ? (smc_u64)(-(S32_MIN_)) : (smc_u64)S32_MAX_;
    mag = mant * (smc_u64)scale;              /* < 2^24 * 2^31 = 2^55: no overflow */
    if (shift < 0) {
        s = -shift;
        mag = s >= 64 ? 0 : (mag >> s);
    } else {
        for (s = 0; s < shift; s++) {
            if (mag > limit)
                break;
            mag <<= 1;
        }
    }
    if (mag > limit)
        mag = limit;
    *out = negative ? (smc_s32)(-(smc_s64)mag) : (smc_s32)mag;
    return SMC_OK;
}

int smc_key_info_matches(const struct smc_key_info *info, smc_u8 size, smc_u32 type)
{
    if (!info)
        return 0;
    if (!(info->flags & SMC_KEYFLAG_READ) || (info->flags & SMC_KEYFLAG_FUNCTION))
        return 0;
    return info->size == size && info->type == type;
}

int smc_type_is_integer(smc_u32 type, smc_u8 is_signed)
{
    smc_u32 prefix = type >> 16;
    if (type == SMC_TYPE_FLAG || type == SMC_TYPE_HEX)
        return 1;
    if (prefix == ((smc_u32)'u' << 8 | 'i'))
        return 1; /* Asahi reads B0AC/B0AP as signed whatever the declared type */
    /* EXP2734: Asahi reads by size only, whatever the declared signedness. A signed
     * declaration on an unsigned quantity is checked per value (smc_client_poll_battery). */
    (void)is_signed;
    if (prefix == ((smc_u32)'s' << 8 | 'i'))
        return 1;
    return 0;
}
