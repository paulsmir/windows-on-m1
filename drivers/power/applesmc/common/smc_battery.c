/* SPDX-License-Identifier: MIT */
/* SMC battery conversion; see smc_battery.h for sources and attribution. */
#include "smc_battery.h"
#include "smc_value.h"

#define K SMC_KEY4
const struct smc_bkey_desc smc_bkey_table[SMC_BK_COUNT] = {
    [SMC_BK_B0AV] = { K('B', '0', 'A', 'V'), 2, 0 },
    [SMC_BK_B0AC] = { K('B', '0', 'A', 'C'), 2, 1 },
    [SMC_BK_B0AP] = { K('B', '0', 'A', 'P'), 4, 1 },
    [SMC_BK_BUIC] = { K('B', 'U', 'I', 'C'), 1, 0 },
    [SMC_BK_B0RM] = { K('B', '0', 'R', 'M'), 2, 0 },
    [SMC_BK_B0FC] = { K('B', '0', 'F', 'C'), 2, 0 },
    [SMC_BK_B0DC] = { K('B', '0', 'D', 'C'), 2, 0 },
    [SMC_BK_B0AT] = { K('B', '0', 'A', 'T'), 2, 0 },
    [SMC_BK_B0CT] = { K('B', '0', 'C', 'T'), 2, 0 },
    [SMC_BK_B0TE] = { K('B', '0', 'T', 'E'), 2, 0 },
    [SMC_BK_B0TF] = { K('B', '0', 'T', 'F'), 2, 0 },
    [SMC_BK_BNCB] = { K('B', 'N', 'C', 'B'), 1, 0 },
    [SMC_BK_BITV] = { K('B', 'I', 'T', 'V'), 2, 0 },
    [SMC_BK_BBAD] = { K('B', 'B', 'A', 'D'), 1, 0 },
    [SMC_BK_BSFC] = { K('B', 'S', 'F', 'C'), 1, 0 },
    [SMC_BK_BCF0] = { K('B', 'C', 'F', '0'), 0, 0 },
    [SMC_BK_CHCE] = { K('C', 'H', 'C', 'E'), 1, 0 },
    [SMC_BK_CHCC] = { K('C', 'H', 'C', 'C'), 1, 0 },
    [SMC_BK_CHIS] = { K('C', 'H', 'I', 'S'), 4, 0 },
    [SMC_BK_CHNC] = { K('C', 'H', 'N', 'C'), 8, 0 },
    [SMC_BK_CH0R] = { K('C', 'H', '0', 'R'), 4, 0 },
    [SMC_BK_ACST] = { K('A', 'C', 'S', 't'), 4, 0 },
    [SMC_BK_ACI] = { K('A', 'C', '-', 'i'), 2, 0 },
    [SMC_BK_ACPW] = { K('A', 'C', 'P', 'W'), 4, 0 },
    [SMC_BK_CHWA] = { K('C', 'H', 'W', 'A'), 1, 0 },
    [SMC_BK_CHLS] = { K('C', 'H', 'L', 'S'), 2, 0 },
    [SMC_BK_CHSC] = { K('C', 'H', 'S', 'C'), 1, 0 },
};
#undef K

/* Bit names from Asahi macsmc-power.c. */
#define CHNC_BATTERY_FULL (1ull << 0)
#define CHNC_BMS_BUSY (1ull << 23)
#define CH0R_LOWER_FLAGS 0xffffull
#define CH0R_BMS_BUSY (1ull << 8)
#define ACST_CAN_BOOT_IBOOT (1ull << 1)
#define CHWA_FIXED_END 80u
#define CHLS_MIN_END 10u
#define CHWA_CHLS_START_OFFSET 5u

enum smc_status smc_battery_store(struct smc_battery_raw *raw, enum smc_bkey k,
                                  const smc_u8 *payload, smc_u32 size)
{
    const struct smc_bkey_desc *d;
    smc_u32 want;
    enum smc_status st;
    if (!raw || (unsigned)k >= SMC_BK_COUNT || !payload)
        return SMC_E_INVAL;
    d = &smc_bkey_table[k];
    want = d->size ? d->size : raw->bcf0_size;
    if (want == 0 || size != want)
        return SMC_E_SIZE;
    if (d->is_signed) {
        smc_s64 v;
        st = smc_decode_s(payload, size, &v);
        if (st == SMC_OK)
            raw->v[k] = v;
    } else {
        smc_u64 v;
        st = smc_decode_u(payload, size, &v);
        if (st == SMC_OK)
            raw->v[k] = (smc_s64)v;
    }
    if (st == SMC_OK)
        raw->present |= 1u << k;
    return st;
}

#define HAS(k) SMC_BRAW_HAS(raw, k)
#define V(k) (raw->v[k])

static int charge_limit(const struct smc_battery_raw *raw)
{
    if (HAS(SMC_BK_CHLS)) {
        smc_u32 end = (smc_u32)V(SMC_BK_CHLS) & 0xffu;
        if (end >= CHLS_MIN_END && end < 100u)
            return (int)end;
        return 0;
    }
    if (HAS(SMC_BK_CHWA) && V(SMC_BK_CHWA))
        return (int)CHWA_FIXED_END;
    return 0;
}

static int on_ac_power(const struct smc_battery_raw *raw)
{
    if (HAS(SMC_BK_CHIS))
        return V(SMC_BK_CHIS) != 0;
    if (HAS(SMC_BK_CHCE))
        return V(SMC_BK_CHCE) != 0;
    return -1;
}

enum smc_charge_state smc_battery_charge_state(const struct smc_battery_raw *raw, int *on_ac)
{
    int ac = on_ac_power(raw);
    int limit;
    if (on_ac)
        *on_ac = ac;
    if (!HAS(SMC_BK_B0AV))
        return SMC_CHG_UNKNOWN;
    /* Asahi order: power input inhibited (except BMS busy) -> discharging. */
    if (HAS(SMC_BK_CH0R) && ((smc_u64)V(SMC_BK_CH0R) & CH0R_LOWER_FLAGS & ~CH0R_BMS_BUSY))
        return SMC_CHG_DISCHARGING;
    if (HAS(SMC_BK_CHCE) && !V(SMC_BK_CHCE))
        return SMC_CHG_DISCHARGING;
    if (!HAS(SMC_BK_CHCE) && ac == 0)
        return SMC_CHG_DISCHARGING;
    if (HAS(SMC_BK_CHCC) && !V(SMC_BK_CHCC))
        return SMC_CHG_DISCHARGING;
    if (HAS(SMC_BK_ACI) && V(SMC_BK_ACI) < 100)
        return SMC_CHG_DISCHARGING;
    if (ac < 0 && !HAS(SMC_BK_CHCE))
        return SMC_CHG_UNKNOWN;
    if (HAS(SMC_BK_BSFC) && V(SMC_BK_BSFC))
        return SMC_CHG_FULL;
    if (HAS(SMC_BK_CHNC)) {
        smc_u64 f = (smc_u64)V(SMC_BK_CHNC);
        int limited = 0;
        limit = charge_limit(raw);
        if (limit > 0 && HAS(SMC_BK_BUIC) &&
            V(SMC_BK_BUIC) >= (smc_s64)(limit - (int)CHWA_CHLS_START_OFFSET))
            limited = 1;
        if (f & CHNC_BATTERY_FULL)
            return SMC_CHG_FULL;
        if (f == CHNC_BMS_BUSY && !limited)
            return SMC_CHG_CHARGING;
        if (f)
            return SMC_CHG_NOT_CHARGING;
        return SMC_CHG_CHARGING;
    }
    /* Asahi fallback: system charging flag (also the only source in live mode, where the
     * 8-byte CHNC cannot be read without the shared buffer). */
    if (HAS(SMC_BK_CHSC))
        return V(SMC_BK_CHSC) ? SMC_CHG_CHARGING : SMC_CHG_NOT_CHARGING;
    return SMC_CHG_UNKNOWN;
}

static smc_u32 mah_to_mwh(smc_u32 mah, smc_u32 mv_nom)
{
    smc_u64 v = (smc_u64)mah * mv_nom / 1000u;
    return v >= SMC_BATT_UNKNOWN_CAPACITY ? SMC_BATT_UNKNOWN_CAPACITY - 1u : (smc_u32)v;
}

static smc_u32 b0rm_mah(const struct smc_battery_raw *raw, int *ok)
{
    smc_u32 v = (smc_u32)V(SMC_BK_B0RM) & 0xffffu;
    *ok = 1;
    if (raw->bcf0_size == 1)
        return v;                                   /* firmware >= 27: little-endian */
    if (raw->bcf0_size == 4)
        return ((v & 0xffu) << 8) | (v >> 8);       /* older: big-endian pass-through */
    *ok = 0;                                        /* unknown layout: do not guess */
    return 0;
}

void smc_battery_derive(const struct smc_battery_raw *raw, struct smc_battery_view *o)
{
    int ac = -1;
    smc_u32 cells = HAS(SMC_BK_BNCB) ? (smc_u32)V(SMC_BK_BNCB) & 0xffu : 0u;
    smc_u32 mv_nom = cells * SMC_NOMINAL_CELL_MV;
    int rm_ok = 0;
    smc_u32 rm = HAS(SMC_BK_B0RM) ? b0rm_mah(raw, &rm_ok) : 0u;
    /* Real units need the nominal voltage (BNCB) and the full/design charge. The remaining
     * charge comes from B0RM, or (EXP2734: B0RM unreadable) from BUIC % of the full charge. */
    int absolute = mv_nom && HAS(SMC_BK_B0FC) && HAS(SMC_BK_B0DC);
    smc_s64 pw = 0;
    int have_pw = 0;

    o->state = smc_battery_charge_state(raw, &ac);
    o->percent = HAS(SMC_BK_BUIC) && V(SMC_BK_BUIC) <= 100 ? (smc_u8)V(SMC_BK_BUIC) : 0xffu;
    o->healthy = !(HAS(SMC_BK_BBAD) && V(SMC_BK_BBAD));
    o->charge_limit_pct = (smc_u8)charge_limit(raw);
    o->cycle_count = HAS(SMC_BK_B0CT) ? (smc_u32)V(SMC_BK_B0CT) & 0xffffu : 0u;

    o->capabilities = SMC_BATT_SYSTEM_BATTERY;
    if (absolute) {
        o->designed_capacity = mah_to_mwh((smc_u32)V(SMC_BK_B0DC) & 0xffffu, mv_nom);
        o->full_charged_capacity = mah_to_mwh((smc_u32)V(SMC_BK_B0FC) & 0xffffu, mv_nom);
        if (HAS(SMC_BK_B0RM) && rm_ok)
            o->capacity = mah_to_mwh(rm, mv_nom);
        else if (o->percent <= 100u)
            o->capacity = (smc_u32)((smc_u64)o->full_charged_capacity * o->percent / 100u);
        else
            o->capacity = SMC_BATT_UNKNOWN_CAPACITY;
    } else {
        o->capabilities |= SMC_BATT_CAPACITY_RELATIVE;
        o->designed_capacity = 100u;
        o->full_charged_capacity = 100u;
        o->capacity = o->percent <= 100u ? o->percent : SMC_BATT_UNKNOWN_CAPACITY;
    }
    o->granularity = absolute ? (mv_nom + 999u) / 1000u : 1u;
    /* Alert1 = low (critical), Alert2 = warning (low): Alert2 is the higher threshold. */
    o->default_alert1 = o->full_charged_capacity * 4u / 100u;
    o->default_alert2 = o->full_charged_capacity * 7u / 100u;

    o->voltage = HAS(SMC_BK_B0AV) ? (smc_u32)V(SMC_BK_B0AV) & 0xffffu : SMC_BATT_UNKNOWN_VOLTAGE;

    o->power_state = 0;
    if (ac > 0)
        o->power_state |= SMC_BATT_POWER_ON_LINE;
    if (o->state == SMC_CHG_DISCHARGING)
        o->power_state |= SMC_BATT_DISCHARGING;
    else if (o->state == SMC_CHG_CHARGING)
        o->power_state |= SMC_BATT_CHARGING;
    /* Asahi's critical signal is BCF0 only; BITV is the design minimum, and a load sag
     * below it must not trigger Windows' critical-battery action. */
    if (HAS(SMC_BK_BCF0) && V(SMC_BK_BCF0))
        o->power_state |= SMC_BATT_CRITICAL;

    /* Rate: magnitude from the SMC, sign from the derived state (PWR1 3.2). */
    if (HAS(SMC_BK_B0AP)) {
        pw = V(SMC_BK_B0AP);
        have_pw = 1;
    } else if (HAS(SMC_BK_B0AC) && HAS(SMC_BK_B0AV)) {
        pw = V(SMC_BK_B0AC) * V(SMC_BK_B0AV) / 1000;
        have_pw = 1;
    }
    if (pw < 0)
        pw = -pw;
    if (pw > 0x7fffffffLL)
        pw = 0x7fffffffLL;
    if (o->capabilities & SMC_BATT_CAPACITY_RELATIVE) {
        /* MS BATTERY_STATUS: a relative rate is "in arbitrary units per hour" of the same
         * units as Capacity (%). |B0AC| mA / B0FC mAh * 100 = % per hour, truncated toward
         * zero; without both keys the rate is unknown, never a mW value. */
        smc_u32 fc = HAS(SMC_BK_B0FC) ? (smc_u32)V(SMC_BK_B0FC) & 0xffffu : 0u;
        smc_s64 ma = HAS(SMC_BK_B0AC) ? V(SMC_BK_B0AC) : 0;
        smc_s64 pct_h;
        if (ma < 0)
            ma = -ma;
        pct_h = fc ? ma * 100 / (smc_s64)fc : 0;
        if (o->state == SMC_CHG_FULL || o->state == SMC_CHG_NOT_CHARGING)
            o->rate = 0;
        else if (!fc || !HAS(SMC_BK_B0AC) || o->state == SMC_CHG_UNKNOWN)
            o->rate = (smc_s32)SMC_BATT_UNKNOWN_RATE;
        else
            o->rate = o->state == SMC_CHG_DISCHARGING ? -(smc_s32)pct_h : (smc_s32)pct_h;
    } else if (o->state == SMC_CHG_FULL || o->state == SMC_CHG_NOT_CHARGING)
        o->rate = 0; /* no flow */
    else if (!have_pw || o->state == SMC_CHG_UNKNOWN)
        o->rate = (smc_s32)SMC_BATT_UNKNOWN_RATE;
    else if (o->state == SMC_CHG_DISCHARGING)
        o->rate = -(smc_s32)pw;
    else
        o->rate = (smc_s32)pw; /* charging */

    o->temperature_dK = HAS(SMC_BK_B0AT) ? (smc_u32)V(SMC_BK_B0AT) & 0xffffu : 0u;
    o->estimated_time_s = SMC_BATT_UNKNOWN_TIME;
    if (o->state == SMC_CHG_DISCHARGING && HAS(SMC_BK_B0TE)) {
        smc_u32 m = (smc_u32)V(SMC_BK_B0TE) & 0xffffu;
        if (m != 0xffffu && m != 0)
            o->estimated_time_s = m * 60u;
    }
}

smc_u32 smc_battery_time_at(const struct smc_battery_view *v, smc_s32 at_rate)
{
    smc_u64 t;
    if (at_rate == 0)
        return v->estimated_time_s;
    /* Capacity and rate share units in both modes (mWh / mW, or % / % per hour). */
    if (at_rate > 0 || at_rate == (smc_s32)SMC_BATT_UNKNOWN_RATE ||
        v->capacity == SMC_BATT_UNKNOWN_CAPACITY)
        return SMC_BATT_UNKNOWN_TIME;
    t = (smc_u64)v->capacity * 3600u / (smc_u64)(-(smc_s64)at_rate);
    return t >= SMC_BATT_UNKNOWN_TIME ? SMC_BATT_UNKNOWN_TIME - 1u : (smc_u32)t;
}

int smc_battery_status_changed(const struct smc_battery_view *a, const struct smc_battery_view *b)
{
    smc_u32 da, step;
    if (a->power_state != b->power_state || a->percent != b->percent ||
        a->state != b->state || a->full_charged_capacity != b->full_charged_capacity ||
        a->capabilities != b->capabilities)
        return 1;
    /* Capacity moves continuously; notify on >= 1 % of full. */
    da = a->capacity > b->capacity ? a->capacity - b->capacity : b->capacity - a->capacity;
    step = a->full_charged_capacity / 100u;
    if (step == 0)
        step = 1;
    return da >= step;
}

int smc_battery_parse_date(const char *s, smc_u32 len, smc_u16 *year, smc_u8 *month, smc_u8 *day)
{
    int i;
    smc_u32 v[3];
    if (!s || len < 6)
        return 0;
    for (i = 0; i < 6; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    for (i = 0; i < 3; i++)
        v[i] = (smc_u32)(s[2 * i] - '0') * 10u + (smc_u32)(s[2 * i + 1] - '0');
    if (v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31)
        return 0;
    *year = (smc_u16)(1992u + v[0]);
    *month = (smc_u8)v[1];
    *day = (smc_u8)v[2];
    return 1;
}

static smc_u32 put_dec(char *p, smc_u32 v)
{
    char t[10];
    smc_u32 n = 0, i;
    do {
        t[n++] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v && n < sizeof(t));
    for (i = 0; i < n; i++)
        p[i] = t[n - 1 - i];
    return n;
}

int smc_battery_unique_id(const struct smc_battery_raw *raw, char *out, smc_u32 out_size)
{
    char buf[40];
    smc_u32 n = 0, i;
    if (out && out_size)
        out[0] = 0;
    if (!raw || !out || !SMC_BRAW_HAS(raw, SMC_BK_BNCB) || !SMC_BRAW_HAS(raw, SMC_BK_B0DC))
        return 0;
    buf[n++] = 'S'; buf[n++] = 'M'; buf[n++] = 'C'; buf[n++] = '-';
    n += put_dec(buf + n, (smc_u32)raw->v[SMC_BK_BNCB] & 0xffu);
    buf[n++] = 'S'; buf[n++] = '-';
    n += put_dec(buf + n, (smc_u32)raw->v[SMC_BK_B0DC] & 0xffffu);
    buf[n++] = 'M'; buf[n++] = 'A'; buf[n++] = 'H';
    if (n + 1 > out_size)
        return 0;
    for (i = 0; i < n; i++)
        out[i] = buf[i];
    out[n] = 0;
    return (int)n;
}

smc_u32 smc_boot_time_unix(smc_u64 now_100ns_1601, smc_u64 since_boot_100ns)
{
    const smc_u64 epoch = 11644473600ull; /* seconds from 1601-01-01 to 1970-01-01 */
    smc_u64 boot;
    if (since_boot_100ns > now_100ns_1601)
        return 0;
    boot = (now_100ns_1601 - since_boot_100ns) / 10000000ull;
    if (boot <= epoch || boot - epoch > 0xffffffffull)
        return 0;
    return (smc_u32)(boot - epoch);
}

smc_u32 smc_battery_permille(const struct smc_battery_view *v)
{
    smc_u64 p;
    if (!v || !v->full_charged_capacity || v->capacity == SMC_BATT_UNKNOWN_CAPACITY)
        return 0xffffffffu;
    p = (smc_u64)v->capacity * 1000u / v->full_charged_capacity;
    return p > 1000u ? 1000u : (smc_u32)p;
}
