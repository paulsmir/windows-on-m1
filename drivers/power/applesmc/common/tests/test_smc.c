/* SPDX-License-Identifier: MIT */
/* Host tests for the AppleSmc common core (PWR1_DESIGN.md sections 1-3). */
#include "../smc_proto.h"
#include "../smc_value.h"
#include "../smc_battery.h"
#include "../smc_events.h"
#include "../smc_rtkit.h"
#include "../smc_client.h"
#include "../smc_ring.h"
#include "../smc_buttons.h"
#include "../smc_keys.h"
#include "sim_smc.h"
#include <math.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c)                                                                 \
    do {                                                                         \
        if (!(c)) {                                                              \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
            failures++;                                                          \
        }                                                                        \
    } while (0)

#define SRAM_BASE 0x23fe00000ull
#define SRAM_SIZE 0x100000ull

static void test_keys(void)
{
    char s[5];
    CHECK(smc_key_from_str("NTAP") == 0x4e544150u); /* Asahi macsmc.h example */
    CHECK(SMC_KEY4('N', 'T', 'A', 'P') == 0x4e544150u);
    smc_key_to_str(smc_key_from_str("AC-i"), s);
    CHECK(strcmp(s, "AC-i") == 0);
    CHECK(smc_key_from_str("AB\x01Z") == 0);
    CHECK(smc_key_from_str("ab") == 0);
    CHECK(smc_key_from_index_reply(0x50415441u) == 0x41544150u);
    smc_key_to_str(0x41000042u, s);
    CHECK(strcmp(s, "A??B") == 0);
}

static void test_messages(void)
{
    smc_u64 m = smc_msg_read(5, smc_key_from_str("B0AV"), 2);
    CHECK(smc_msg_cmd(m) == SMC_MSG_READ_KEY);
    CHECK(smc_msg_id(m) == 5);
    CHECK(smc_msg_size(m) == 2);
    CHECK(smc_msg_wsize(m) == 0);
    CHECK(smc_msg_arg(m) == smc_key_from_str("B0AV"));
    CHECK(smc_msg_read(0, 1, 0) == 0);
    CHECK(smc_msg_read(0, 1, 256) == 0);
    CHECK(smc_msg_read(16, 1, 2) == 0);
    CHECK(smc_msg_initialize(0) == 0x17u);
    m = smc_msg_key_by_index(3, 7);
    CHECK(smc_msg_cmd(m) == SMC_MSG_GET_KEY_BY_INDEX && smc_msg_arg(m) == 7 && smc_msg_id(m) == 3);
}

/* Safety invariant (PWR1 3.3): the v1 policy can never produce a key write. */
static void test_write_policy(void)
{
    static const char *keys[] = { "NTAP", "CHTE", "CH0C", "CH0I", "CH0K", "CH0B", "CHWA",
                                  "CHLS", "MBSE", "gP0d", "B0AV" };
    smc_key allow[1];
    struct smc_write_policy one = { allow, 1 };
    enum smc_status st;
    size_t i;
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        smc_key k = smc_key_from_str(keys[i]);
        CHECK(!smc_policy_allows(&smc_policy_read_only, k));
        CHECK(smc_msg_write(&smc_policy_read_only, 1, k, 1, &st) == 0 && st == SMC_E_POLICY);
        CHECK(smc_msg_rw(&smc_policy_read_only, 1, k, 1, 1, &st) == 0 && st == SMC_E_POLICY);
    }
    CHECK(smc_policy_read_only.count == 0);
    /* a non-empty policy is honoured exactly */
    allow[0] = smc_key_from_str("NTAP");
    CHECK(smc_msg_write(&one, 2, allow[0], 1, &st) != 0 && st == SMC_OK);
    CHECK(smc_msg_write(&one, 2, smc_key_from_str("CHWA"), 1, &st) == 0 && st == SMC_E_POLICY);
    CHECK(smc_msg_write(&one, 2, allow[0], 0, &st) == 0 && st == SMC_E_INVAL);
}

static void test_reply(void)
{
    smc_u8 d[4] = { 0 };
    smc_u64 ok = 0 | (3ull << 12) | (2ull << 16) | (0x30a2ull << 32);
    CHECK(smc_reply_check(ok, 3, 2, d, 4) == SMC_OK && d[0] == 0xa2 && d[1] == 0x30);
    CHECK(smc_reply_check(ok, 4, 2, d, 4) == SMC_E_ID);
    CHECK(smc_reply_check(ok, 3, 4, d, 4) == SMC_E_SIZE);
    CHECK(smc_reply_check(ok | 0x84u, 3, 2, d, 4) == SMC_E_RESULT);
    CHECK(smc_reply_check(0x18u | (0x72010101ull << 32), 3, 2, d, 4) == SMC_E_NOT_REPLY);
    CHECK(smc_reply_check(ok, 3, 2, d, 1) == SMC_E_INVAL);
    /* bits [31:24] are not part of the size (Asahi field width) */
    CHECK(smc_reply_check(ok | (0x55ull << 24), 3, 2, d, 4) == SMC_OK);
}

static void test_ids(void)
{
    struct smc_ids ids = { 1, 0, 0 };
    smc_u8 id, seen[16] = { 0 };
    int i;
    for (i = 0; i < 16; i++) {
        CHECK(smc_id_alloc(&ids, &id));
        CHECK(!seen[id]);
        seen[id] = 1;
    }
    CHECK(!smc_id_alloc(&ids, &id));
    smc_id_release(&ids, 9);
    CHECK(smc_id_alloc(&ids, &id) && id == 9);
}

static smc_u32 fbits(float f)
{
    smc_u32 b;
    memcpy(&b, &f, 4);
    return b;
}

static void test_float(void)
{
    static const float vals[] = { 0.0f, -0.0f, 1.0f, -1.0f, 0.5f, 3.75f, 12.345f, -7.8125f,
                                  1e-3f, 1e-20f, 65535.9f, 2147483.0f, 1e9f, -1e9f, 3.4e38f,
                                  1.17549435e-38f, 1.0e-45f, 123456.789f };
    static const smc_s32 scales[] = { 1, 10, 1000, 1000000 };
    size_t i, j;
    smc_s32 out;
    for (i = 0; i < sizeof(vals) / sizeof(vals[0]); i++)
        for (j = 0; j < sizeof(scales) / sizeof(scales[0]); j++) {
            double want = (double)vals[i] * scales[j];
            double t = want < 0 ? ceil(want) : floor(want);
            if (t > 2147483647.0)
                t = 2147483647.0;
            if (t < -2147483648.0)
                t = -2147483648.0;
            CHECK(smc_f32_scaled(fbits(vals[i]), scales[j], &out) == SMC_OK);
            if ((double)out != t)
                fprintf(stderr, "float %g * %d: got %d want %.0f\n", vals[i], scales[j], out, t);
            CHECK((double)out == t);
        }
    CHECK(smc_f32_scaled(0x7f800000u, 1, &out) == SMC_OK && out == 2147483647);
    CHECK(smc_f32_scaled(0xff800000u, 1, &out) == SMC_OK && out == (-2147483647 - 1));
    CHECK(smc_f32_scaled(0x7fc00000u, 1, &out) == SMC_E_INVAL);
    CHECK(smc_f32_scaled(fbits(1.0f), 0, &out) == SMC_E_INVAL);
    /* randomized against the host FPU */
    srand(1234);
    for (i = 0; i < 200000; i++) {
        smc_u32 b = ((smc_u32)rand() << 16) ^ (smc_u32)rand();
        float f;
        double want, t;
        memcpy(&f, &b, 4);
        if (isnan(f))
            continue;
        want = (double)f * 1000.0;
        t = want < 0 ? ceil(want) : floor(want);
        if (t > 2147483647.0)
            t = 2147483647.0;
        if (t < -2147483648.0)
            t = -2147483648.0;
        CHECK(smc_f32_scaled(b, 1000, &out) == SMC_OK);
        if ((double)out != t) {
            fprintf(stderr, "random 0x%08x: got %d want %.0f\n", b, out, t);
            failures++;
            break;
        }
    }
}

static void test_decode(void)
{
    smc_u8 b[8] = { 0xff, 0xfe, 0, 0, 0, 0, 0, 0x80 };
    smc_s64 s;
    smc_u64 u;
    CHECK(smc_decode_s(b, 2, &s) == SMC_OK && s == -257);
    CHECK(smc_decode_s(b, 1, &s) == SMC_OK && s == -1);
    CHECK(smc_decode_u(b, 2, &u) == SMC_OK && u == 0xfeffu);
    CHECK(smc_decode_u(b, 3, &u) == SMC_E_INVAL);
    CHECK(smc_decode_s(b, 8, &s) == SMC_OK && s < 0);
}

static void put(struct smc_battery_raw *r, enum smc_bkey k, smc_s64 v)
{
    r->v[k] = v;
    r->present |= 1u << k;
}

static void base_battery(struct smc_battery_raw *r, int on_ac)
{
    memset(r, 0, sizeof(*r));
    r->bcf0_size = 1;
    put(r, SMC_BK_B0AV, 12450);
    put(r, SMC_BK_B0AC, on_ac ? 1500 : -800);
    put(r, SMC_BK_B0AP, on_ac ? 18000 : -9960);
    put(r, SMC_BK_BUIC, 50);
    put(r, SMC_BK_B0RM, 2100);
    put(r, SMC_BK_B0FC, 4200);
    put(r, SMC_BK_B0DC, 4380);
    put(r, SMC_BK_B0AT, 3031);
    put(r, SMC_BK_B0CT, 123);
    put(r, SMC_BK_B0TE, 300);
    put(r, SMC_BK_BNCB, 3);
    put(r, SMC_BK_BITV, 9000);
    put(r, SMC_BK_BBAD, 0);
    put(r, SMC_BK_BSFC, 0);
    put(r, SMC_BK_BCF0, 0);
    put(r, SMC_BK_CHCE, on_ac);
    put(r, SMC_BK_CHCC, on_ac);
    put(r, SMC_BK_CHIS, on_ac);
    put(r, SMC_BK_CHNC, 0);
    put(r, SMC_BK_CH0R, 0);
}

static void test_battery(void)
{
    struct smc_battery_raw r;
    struct smc_battery_view v, w;

    /* on battery */
    base_battery(&r, 0);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_DISCHARGING);
    CHECK(v.power_state == SMC_BATT_DISCHARGING);
    CHECK(v.capabilities == SMC_BATT_SYSTEM_BATTERY);
    CHECK(v.designed_capacity == 4380u * 11400u / 1000u); /* 49932 mWh: J313 label 49.9 Wh */
    CHECK(v.full_charged_capacity == 47880u);
    CHECK(v.capacity == 23940u);
    CHECK(v.voltage == 12450u);
    CHECK(v.rate == -9960);
    CHECK(v.temperature_dK == 3031u);
    CHECK(v.estimated_time_s == 300u * 60u);
    CHECK(v.cycle_count == 123u && v.percent == 50 && v.healthy);

    /* rate sign follows the state, not the SMC sign convention */
    put(&r, SMC_BK_B0AP, 9960);
    smc_battery_derive(&r, &w);
    CHECK(w.rate == -9960);

    /* charging on AC */
    base_battery(&r, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_CHARGING);
    CHECK(v.power_state == (SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING));
    CHECK(v.rate == 18000);
    CHECK(v.estimated_time_s == SMC_BATT_UNKNOWN_TIME);
    put(&r, SMC_BK_B0AP, -18000);
    smc_battery_derive(&r, &w);
    CHECK(w.rate == 18000);

    /* no CHNC (live mode): CHSC decides, as Asahi's fallback */
    r.present &= ~(1u << SMC_BK_CHNC);
    put(&r, SMC_BK_CHSC, 1);
    smc_battery_derive(&r, &w);
    CHECK(w.state == SMC_CHG_CHARGING);
    put(&r, SMC_BK_CHSC, 0);
    smc_battery_derive(&r, &w);
    CHECK(w.state == SMC_CHG_NOT_CHARGING);
    r.present &= ~(1u << SMC_BK_CHSC);
    smc_battery_derive(&r, &w);
    CHECK(w.state == SMC_CHG_UNKNOWN);
    put(&r, SMC_BK_CHNC, 0);
    /* full */
    put(&r, SMC_BK_BSFC, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_FULL && v.power_state == SMC_BATT_POWER_ON_LINE && v.rate == 0);

    /* inhibited by the 80 % limit: on AC, not charging */
    base_battery(&r, 1);
    put(&r, SMC_BK_BUIC, 80);
    put(&r, SMC_BK_CHWA, 1);
    put(&r, SMC_BK_CHNC, 1ll << 24);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_NOT_CHARGING && v.charge_limit_pct == 80);
    CHECK(v.power_state == SMC_BATT_POWER_ON_LINE && v.rate == 0);
    /* BMS busy alone counts as charging when not limited */
    put(&r, SMC_BK_BUIC, 50);
    put(&r, SMC_BK_CHNC, 1ll << 23);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_CHARGING);
    /* power input inhibited (CH0R low flags) -> discharging even on AC */
    put(&r, SMC_BK_CH0R, 1 << 4);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_DISCHARGING && (v.power_state & SMC_BATT_POWER_ON_LINE));
    /* ... except BMS busy */
    put(&r, SMC_BK_CH0R, 1 << 8);
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_CHARGING);

    /* critical by BCF0 and by voltage below BITV */
    base_battery(&r, 0);
    put(&r, SMC_BK_BCF0, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.power_state & SMC_BATT_CRITICAL);
    /* a voltage sag below BITV alone is not critical (Asahi: BCF0 only) */
    base_battery(&r, 0);
    put(&r, SMC_BK_B0AV, 8999);
    smc_battery_derive(&r, &v);
    CHECK(!(v.power_state & SMC_BATT_CRITICAL));

    /* B0RM byte order chosen by the BCF0 size; unknown layout -> B0RM is never guessed,
     * the remaining charge comes from BUIC % of full (still mWh) */
    base_battery(&r, 0);
    r.bcf0_size = 4;
    put(&r, SMC_BK_B0RM, 0x3408); /* 0x0834 = 2100 big-endian on the wire */
    smc_battery_derive(&r, &v);
    CHECK(v.capacity == 23940u);
    r.bcf0_size = 0;
    put(&r, SMC_BK_BUIC, 40);
    smc_battery_derive(&r, &v);
    CHECK(!(v.capabilities & SMC_BATT_CAPACITY_RELATIVE));
    CHECK(v.capacity == 47880u * 40u / 100u && v.full_charged_capacity == 47880u);

    /* no cell count -> relative */
    base_battery(&r, 0);
    r.present &= ~(1u << SMC_BK_BNCB);
    smc_battery_derive(&r, &v);
    CHECK((v.capabilities & SMC_BATT_CAPACITY_RELATIVE) && v.capacity == 50u);

    /* nothing known -> unknown everything, no invented values */
    memset(&r, 0, sizeof(r));
    smc_battery_derive(&r, &v);
    CHECK(v.state == SMC_CHG_UNKNOWN && v.voltage == SMC_BATT_UNKNOWN_VOLTAGE);
    CHECK(v.capacity == SMC_BATT_UNKNOWN_CAPACITY && v.rate == (smc_s32)SMC_BATT_UNKNOWN_RATE);
    CHECK(v.power_state == 0 && v.temperature_dK == 0);

    /* change detection */
    base_battery(&r, 0);
    smc_battery_derive(&r, &v);
    w = v;
    CHECK(!smc_battery_status_changed(&v, &w));
    w.capacity = v.capacity - 100u; /* < 1 % of 47880 */
    CHECK(!smc_battery_status_changed(&v, &w));
    w.capacity = v.capacity - 479u;
    CHECK(smc_battery_status_changed(&v, &w));
    w = v;
    w.power_state |= SMC_BATT_POWER_ON_LINE;
    CHECK(smc_battery_status_changed(&v, &w));

    /* manufacture date */
    {
        smc_u16 y;
        smc_u8 mo, d;
        CHECK(smc_battery_parse_date("280615", 6, &y, &mo, &d) && y == 2020 && mo == 6 && d == 15);
        CHECK(!smc_battery_parse_date("28061", 5, &y, &mo, &d));
        CHECK(!smc_battery_parse_date("281315", 6, &y, &mo, &d));
    }

    /* store rejects a payload of the wrong size */
    memset(&r, 0, sizeof(r));
    {
        smc_u8 p[4] = { 1, 2, 3, 4 };
        CHECK(smc_battery_store(&r, SMC_BK_B0AV, p, 4) == SMC_E_SIZE);
        CHECK(smc_battery_store(&r, SMC_BK_BCF0, p, 1) == SMC_E_SIZE); /* layout unknown */
        r.bcf0_size = 4;
        CHECK(smc_battery_store(&r, SMC_BK_BCF0, p, 4) == SMC_OK && r.v[SMC_BK_BCF0] == 0x04030201);
        CHECK(smc_battery_store(&r, SMC_BK_B0AC, (const smc_u8 *)"\x00\x80", 2) == SMC_OK &&
              r.v[SMC_BK_B0AC] == -32768);
    }
}

/* PWR3_BATTERY_CONTRACT.md: one case per Windows status bit / charge-state branch. */
#define DROP(r, k) ((r)->present &= ~(1u << (k)))
struct xlat_case {
    const char *name;
    int on_ac;           /* base_battery fixture */
    enum smc_bkey k1;    /* first override (SMC_BK_COUNT = none) */
    smc_s64 v1;          /* value; INT64_MIN = drop the key */
    enum smc_bkey k2;
    smc_s64 v2;
    enum smc_charge_state state;
    smc_u32 power_state; /* exact BATTERY_STATUS.PowerState */
    int rate_sign;       /* -1, 0, +1, 2 = BATTERY_UNKNOWN_RATE */
};
#define NONE SMC_BK_COUNT, 0
#define GONE INT64_MIN
static const struct xlat_case xlat_cases[] = {
    { "battery", 0, NONE, NONE, SMC_CHG_DISCHARGING, SMC_BATT_DISCHARGING, -1 },
    { "ac charging", 1, NONE, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "ac full (BSFC)", 1, SMC_BK_BSFC, 1, NONE, SMC_CHG_FULL, SMC_BATT_POWER_ON_LINE, 0 },
    { "ac full (CHNC bit0)", 1, SMC_BK_CHNC, 1, NONE, SMC_CHG_FULL, SMC_BATT_POWER_ON_LINE, 0 },
    { "ac inhibited (CHNC)", 1, SMC_BK_CHNC, 1ll << 24, NONE, SMC_CHG_NOT_CHARGING,
      SMC_BATT_POWER_ON_LINE, 0 },
    { "ac BMS busy", 1, SMC_BK_CHNC, 1ll << 23, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "ac input inhibited (CH0R)", 1, SMC_BK_CH0R, 1, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_DISCHARGING, -1 },
    { "ac CH0R BMS busy only", 1, SMC_BK_CH0R, 1 << 8, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "ac CH0R high bits ignored", 1, SMC_BK_CH0R, 1 << 16, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "ac charging disabled (CHCE=0)", 1, SMC_BK_CHCE, 0, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_DISCHARGING, -1 },
    { "ac charger not connected (CHCC=0)", 1, SMC_BK_CHCC, 0, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_DISCHARGING, -1 },
    { "ac weak input (AC-i<100)", 1, SMC_BK_ACI, 99, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_DISCHARGING, -1 },
    { "ac input AC-i=100", 1, SMC_BK_ACI, 100, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "online from CHCE when CHIS absent", 1, SMC_BK_CHIS, GONE, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING, 1 },
    { "no CHIS/CHCE: unknown", 1, SMC_BK_CHIS, GONE, SMC_BK_CHCE, GONE, SMC_CHG_UNKNOWN, 0, 2 },
    { "no B0AV: unknown", 0, SMC_BK_B0AV, GONE, NONE, SMC_CHG_UNKNOWN, 0, 2 },
    { "critical while discharging", 0, SMC_BK_BCF0, 1, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_DISCHARGING | SMC_BATT_CRITICAL, -1 },
    { "critical while charging", 1, SMC_BK_BCF0, 1, NONE, SMC_CHG_CHARGING,
      SMC_BATT_POWER_ON_LINE | SMC_BATT_CHARGING | SMC_BATT_CRITICAL, 1 },
    { "rate from B0AC*B0AV", 0, SMC_BK_B0AP, GONE, NONE, SMC_CHG_DISCHARGING,
      SMC_BATT_DISCHARGING, -1 },
    { "no rate source", 0, SMC_BK_B0AP, GONE, SMC_BK_B0AC, GONE, SMC_CHG_DISCHARGING,
      SMC_BATT_DISCHARGING, 2 },
    { "relative mode discharging: rate in % per hour", 0, SMC_BK_BNCB, GONE, NONE,
      SMC_CHG_DISCHARGING, SMC_BATT_DISCHARGING, -1 },
    { "relative mode, no current: rate unknown", 0, SMC_BK_BNCB, GONE, SMC_BK_B0AC, GONE,
      SMC_CHG_DISCHARGING, SMC_BATT_DISCHARGING, 2 },
    { "relative mode full: rate 0", 1, SMC_BK_BNCB, GONE, SMC_BK_BSFC, 1, SMC_CHG_FULL,
      SMC_BATT_POWER_ON_LINE, 0 },
};

static void apply(struct smc_battery_raw *r, enum smc_bkey k, smc_s64 v)
{
    if (k == SMC_BK_COUNT)
        return;
    if (v == GONE)
        DROP(r, k);
    else
        put(r, k, v);
}

static void test_translation(void)
{
    struct smc_battery_raw r;
    struct smc_battery_view v;
    unsigned i;

    /* status bits and charge-state branches */
    for (i = 0; i < sizeof(xlat_cases) / sizeof(xlat_cases[0]); i++) {
        const struct xlat_case *c = &xlat_cases[i];
        int sign;
        base_battery(&r, c->on_ac);
        apply(&r, c->k1, c->v1);
        apply(&r, c->k2, c->v2);
        smc_battery_derive(&r, &v);
        if (v.rate == (smc_s32)SMC_BATT_UNKNOWN_RATE)
            sign = 2;
        else
            sign = v.rate < 0 ? -1 : v.rate > 0;
        if (v.state != c->state || v.power_state != c->power_state || sign != c->rate_sign) {
            fprintf(stderr, "xlat '%s': state %d/%d power_state %#x/%#x rate %d (sign %d/%d)\n",
                    c->name, v.state, c->state, v.power_state, c->power_state, v.rate, sign,
                    c->rate_sign);
            failures++;
        }
        /* invariants for every case */
        CHECK(v.capabilities & SMC_BATT_SYSTEM_BATTERY);
        CHECK(!((v.power_state & SMC_BATT_CHARGING) && (v.power_state & SMC_BATT_DISCHARGING)));
        CHECK(v.power_state <= 0xfu);
    }

    /* rate: B0AC*B0AV/1000 fallback is exact and signed by state */
    base_battery(&r, 0);
    DROP(&r, SMC_BK_B0AP);
    smc_battery_derive(&r, &v);
    CHECK(v.rate == -(800 * 12450 / 1000));
    /* rate magnitude clamps below BATTERY_UNKNOWN_RATE (never collides with it) */
    base_battery(&r, 0);
    put(&r, SMC_BK_B0AP, -2147483647ll - 1);
    smc_battery_derive(&r, &v);
    CHECK(v.rate == -2147483647 && v.rate != (smc_s32)SMC_BATT_UNKNOWN_RATE);

    /* energy: mWh = mAh * 3800 * cells / 1000, per cell count */
    for (i = 1; i <= 4; i++) {
        base_battery(&r, 0);
        put(&r, SMC_BK_BNCB, i);
        put(&r, SMC_BK_B0DC, 1000);
        put(&r, SMC_BK_B0FC, 999);
        put(&r, SMC_BK_B0RM, 1);
        smc_battery_derive(&r, &v);
        CHECK(v.designed_capacity == 3800u * i);
        CHECK(v.full_charged_capacity == 999u * 3800u * i / 1000u);
        CHECK(v.capacity == 3800u * i / 1000u);
        CHECK(v.granularity == (3800u * i + 999u) / 1000u);
        /* MS Learn BATTERY_INFORMATION: Alert1 = low/critical, Alert2 = warning/low, i.e.
         * Alert2 is the higher threshold under either reading of the page. */
        CHECK(v.default_alert1 == v.full_charged_capacity * 4u / 100u);
        CHECK(v.default_alert2 == v.full_charged_capacity * 7u / 100u);
        CHECK(v.default_alert2 >= v.default_alert1);
    }
    /* J313: 3 cells -> 11.4 mWh per mAh -> granularity 12 mWh */
    base_battery(&r, 0);
    smc_battery_derive(&r, &v);
    CHECK(v.granularity == 12u);
    /* 16-bit capacity keys: upper bits ignored */
    put(&r, SMC_BK_B0DC, 0x10000 + 1000);
    smc_battery_derive(&r, &v);
    CHECK(v.designed_capacity == 11400u);

    /* relative mode: capacities in %, granularity 1, alerts 7/4 */
    base_battery(&r, 0);
    DROP(&r, SMC_BK_BNCB);
    smc_battery_derive(&r, &v);
    CHECK(v.capabilities == (SMC_BATT_SYSTEM_BATTERY | SMC_BATT_CAPACITY_RELATIVE));
    CHECK(v.designed_capacity == 100u && v.full_charged_capacity == 100u && v.capacity == 50u);
    CHECK(v.granularity == 1u && v.default_alert1 == 4u && v.default_alert2 == 7u);
    /* BUIC out of range -> percent unknown, relative capacity unknown */
    put(&r, SMC_BK_BUIC, 101);
    smc_battery_derive(&r, &v);
    CHECK(v.percent == 0xffu && v.capacity == SMC_BATT_UNKNOWN_CAPACITY);

    /* voltage: mV passthrough (16 bit), unknown when absent */
    base_battery(&r, 0);
    smc_battery_derive(&r, &v);
    CHECK(v.voltage == 12450u);
    DROP(&r, SMC_BK_B0AV);
    smc_battery_derive(&r, &v);
    CHECK(v.voltage == SMC_BATT_UNKNOWN_VOLTAGE);

    /* temperature: 0.1 K passthrough; absent -> 0 (= not reported) */
    base_battery(&r, 0);
    put(&r, SMC_BK_B0AT, 2981); /* 25.0 C */
    smc_battery_derive(&r, &v);
    CHECK(v.temperature_dK == 2981u);
    DROP(&r, SMC_BK_B0AT);
    smc_battery_derive(&r, &v);
    CHECK(v.temperature_dK == 0u);

    /* time: B0TE minutes -> s while discharging; 0 / 0xffff / charging -> unknown */
    base_battery(&r, 0);
    put(&r, SMC_BK_B0TE, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.estimated_time_s == 60u);
    put(&r, SMC_BK_B0TE, 0);
    smc_battery_derive(&r, &v);
    CHECK(v.estimated_time_s == SMC_BATT_UNKNOWN_TIME);
    put(&r, SMC_BK_B0TE, 0xffff);
    smc_battery_derive(&r, &v);
    CHECK(v.estimated_time_s == SMC_BATT_UNKNOWN_TIME);
    base_battery(&r, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.estimated_time_s == SMC_BATT_UNKNOWN_TIME);

    /* time at a hypothetical rate (BatteryEstimatedTime with AtRate) */
    base_battery(&r, 0);
    smc_battery_derive(&r, &v);
    CHECK(smc_battery_time_at(&v, 0) == 300u * 60u);
    CHECK(smc_battery_time_at(&v, -23940) == 3600u);  /* 23940 mWh at 23.94 W */
    CHECK(smc_battery_time_at(&v, -1) == 23940u * 3600u);
    CHECK(smc_battery_time_at(&v, 5000) == SMC_BATT_UNKNOWN_TIME);
    CHECK(smc_battery_time_at(&v, (smc_s32)SMC_BATT_UNKNOWN_RATE) == SMC_BATT_UNKNOWN_TIME);
    v.capacity = 0xfffffffeu;
    CHECK(smc_battery_time_at(&v, -1) == SMC_BATT_UNKNOWN_TIME - 1u);
    v.capacity = SMC_BATT_UNKNOWN_CAPACITY;
    CHECK(smc_battery_time_at(&v, -1000) == SMC_BATT_UNKNOWN_TIME);
    base_battery(&r, 0);
    DROP(&r, SMC_BK_BNCB);
    smc_battery_derive(&r, &v);
    CHECK(smc_battery_time_at(&v, -1000) == 50u * 3600u / 1000u); /* relative: % / (%/h) */

    /* cycle count 16 bit, health from BBAD */
    base_battery(&r, 0);
    put(&r, SMC_BK_B0CT, 0x10005);
    put(&r, SMC_BK_BBAD, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.cycle_count == 5u && !v.healthy);

    /* charge limit (read only): CHLS end 10..99 wins over CHWA; CHWA -> 80 */
    base_battery(&r, 1);
    put(&r, SMC_BK_CHLS, 9);
    smc_battery_derive(&r, &v);
    CHECK(v.charge_limit_pct == 0);
    put(&r, SMC_BK_CHLS, 10);
    smc_battery_derive(&r, &v);
    CHECK(v.charge_limit_pct == 10);
    put(&r, SMC_BK_CHLS, 100);
    put(&r, SMC_BK_CHWA, 1);
    smc_battery_derive(&r, &v);
    CHECK(v.charge_limit_pct == 0); /* CHLS present but "no limit" wins */
    DROP(&r, SMC_BK_CHLS);
    smc_battery_derive(&r, &v);
    CHECK(v.charge_limit_pct == 80);

    /* notify triggers: capabilities and charge state */
    {
        struct smc_battery_view a, b;
        base_battery(&r, 0);
        smc_battery_derive(&r, &a);
        b = a;
        b.capabilities |= SMC_BATT_CAPACITY_RELATIVE;
        CHECK(smc_battery_status_changed(&a, &b));
        b = a;
        b.state = SMC_CHG_FULL;
        CHECK(smc_battery_status_changed(&a, &b));
        b = a;
        b.voltage += 100; /* voltage alone is not a notify reason */
        CHECK(!smc_battery_status_changed(&a, &b));
    }
}
#undef NONE
#undef GONE

static void test_events(void)
{
    struct smc_event e;
    struct smc_lid_tracker t = { 0, 0 };
    smc_event_decode(0x72010601u, &e);
    CHECK(e.kind == SMC_EV_POWER_BUTTON && e.pressed == 1);
    smc_event_decode(0x72010100u, &e);
    CHECK(e.kind == SMC_EV_POWER_BUTTON && e.pressed == 0);
    smc_event_decode(0x7201fe01u, &e);
    CHECK(e.kind == SMC_EV_POWER_HELD_SHORT);
    smc_event_decode(0x72010001u, &e);
    CHECK(e.kind == SMC_EV_POWER_HELD_LONG && e.pressed);
    smc_event_decode(0x72030100u, &e);
    CHECK(e.kind == SMC_EV_LID && e.lid_closed);
    smc_event_decode(0x72030000u, &e);
    CHECK(e.kind == SMC_EV_LID && !e.lid_closed);
    smc_event_decode(0x71010123u, &e);
    CHECK(e.kind == SMC_EV_SUPPLY_CHANGED);
    smc_event_decode(0x71060001u, &e);
    CHECK(e.kind == SMC_EV_SUPPLY_CHANGED);
    smc_event_decode(0x71130002u, &e);
    CHECK(e.kind == SMC_EV_SUPPLY_CHANGED);
    smc_event_decode(0x71020000u, &e);
    CHECK(e.kind == SMC_EV_BATTERY_CRITICAL);
    smc_event_decode(0x71020001u, &e);
    CHECK(e.kind == SMC_EV_UNKNOWN);
    smc_event_decode(0x72990000u, &e);
    CHECK(e.kind == SMC_EV_UNKNOWN);

    CHECK(smc_lid_initial(&t, 0) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_INITIAL | SMC_SYS_BUTTON_LID_OPEN));
    CHECK(smc_lid_event(&t, 0) == 0);
    CHECK(smc_lid_event(&t, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_CLOSED));
    CHECK(smc_lid_event(&t, 1) == 0);
    CHECK(smc_power_button_event(1, 0) == SMC_SYS_BUTTON_POWER);
    CHECK(smc_power_button_event(1, 1) == SMC_SYS_BUTTON_WAKE);
    CHECK(smc_power_button_event(0, 0) == 0);
}

static int no_writes(const struct sim_smc *s)
{
    smc_u32 i;
    for (i = 0; i < s->nlog; i++)
        if (s->log[i].ep == SMC_ENDPOINT && smc_msg_is_write(s->log[i].msg))
            return 0;
    return 1;
}

static void setup(struct sim_smc *s, struct smc_client *c)
{
    struct smc_platform p;
    sim_init(s, SRAM_BASE);
    sim_platform(s, &p);
    smc_client_init(c, &p, SRAM_BASE, SRAM_SIZE);
}

static void test_event_actions(void)
{
    static const struct { smc_u32 id; smc_u32 act; } cases[] = {
        { 0x72010101u, SMC_ACT_POWER_BUTTON },   /* power key down */
        { 0x72010100u, SMC_ACT_NONE },           /* power key up */
        { 0x72010601u, SMC_ACT_POWER_BUTTON },   /* Touch ID key down */
        { 0x7201fe01u, SMC_ACT_COUNT_ONLY },     /* held short */
        { 0x72010001u, SMC_ACT_COUNT_ONLY },     /* held long: SMC forces off itself */
        { 0x72030100u, SMC_ACT_LID },            /* lid closed */
        { 0x72030000u, SMC_ACT_LID },            /* lid open */
        { 0x71010100u, SMC_ACT_BATTERY_REFRESH },/* charger status */
        { 0x710101ffu, SMC_ACT_BATTERY_REFRESH },
        { 0x71060005u, SMC_ACT_BATTERY_REFRESH },/* port charge state */
        { 0x71130001u, SMC_ACT_BATTERY_REFRESH },/* connector insert/remove */
        { 0x71020000u, SMC_ACT_BATTERY_REFRESH },/* critical: re-read BCF0 */
        { 0x71020001u, SMC_ACT_COUNT_ONLY },     /* not the critical id */
        { 0x71010200u, SMC_ACT_COUNT_ONLY },     /* outside the charger mask */
        { 0x72020101u, SMC_ACT_COUNT_ONLY },     /* other 0x72 type */
        { 0x00000000u, SMC_ACT_COUNT_ONLY },
    };
    unsigned i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct smc_event ev;
        smc_event_decode(cases[i].id, &ev);
        if (smc_event_actions(&ev) != cases[i].act) {
            fprintf(stderr, "event %#x: actions %#x want %#x\n", cases[i].id,
                    smc_event_actions(&ev), cases[i].act);
            failures++;
        }
    }
}

static void test_rtkit_wake(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    setup(&s, &c);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(c.rtk.phase == RTK_READY);
    CHECK(c.rtk.version == 12);
    CHECK(c.rtk.flags & RTK_F_HELLO);
    CHECK(c.rtk.flags & RTK_F_EPMAP);
    CHECK(c.rtk.flags & RTK_F_SYSLOG_BUF);
    CHECK(c.rtk.flags & RTK_F_CRASHLOG_BUF);
    CHECK(c.rtk.shmem == SRAM_BASE + 0x1000u);
    CHECK(rtk_has_endpoint(&c.rtk, 0x20) && rtk_has_endpoint(&c.rtk, 2) && !rtk_has_endpoint(&c.rtk, 3));
    /* first AP message is IOP power INIT; system endpoints 1,2,4 started; then AP ON */
    CHECK(s.log[0].ep == 0 && rtk_mgmt_type(s.log[0].msg) == RTK_MGMT_SET_IOP_PWR &&
          (s.log[0].msg & 0xffff) == RTK_PWR_INIT);
    {
        smc_u32 i, starts = 0, ap_on = 0, init = 0;
        for (i = 0; i < s.nlog; i++) {
            if (s.log[i].ep == 0 && rtk_mgmt_type(s.log[i].msg) == RTK_MGMT_STARTEP)
                starts++;
            if (s.log[i].ep == 0 && rtk_mgmt_type(s.log[i].msg) == RTK_MGMT_SET_AP_PWR)
                ap_on++;
            if (s.log[i].ep == 0x20 && smc_msg_cmd(s.log[i].msg) == SMC_MSG_INITIALIZE)
                init++;
        }
        CHECK(starts == 4); /* 1, 2, 4 and 0x20 */
        CHECK(ap_on == 1 && init == 1);
    }
    /* syslog LOG must be echoed, ioreport 0x8 too */
    sim_push(&s, RTK_EP_SYSLOG, (5ull << 52) | 3);
    sim_push(&s, RTK_EP_IOREPORT, (8ull << 52) | 1);
    {
        smc_u32 before = s.nlog;
        smc_client_service(&c, 8);
        CHECK(s.nlog == before + 2);
        CHECK(s.log[before].ep == RTK_EP_SYSLOG && s.log[before].msg == ((5ull << 52) | 3));
        CHECK(c.rtk.syslog_acks == 1 && c.rtk.ioreport_acks == 1);
    }
    /* notification is queued as an event */
    sim_push(&s, SMC_ENDPOINT, 0x18u | (0x72030100ull << 32));
    smc_client_service(&c, 4);
    {
        smc_u32 id;
        CHECK(smc_client_pop_event(&c, &id) && id == 0x72030100u);
        CHECK(!smc_client_pop_event(&c, &id));
    }
    /* quiesce */
    CHECK(smc_client_quiesce(&c, 100000) == SMC_OK && c.rtk.phase == RTK_QUIESCED);
    CHECK(no_writes(&s));
}

static void test_rtkit_variants(void)
{
    static struct sim_smc s;
    static struct smc_client c;

    /* wake-path review D3: IOP power ack ON without a completed EPMAP. Asahi apple_rtkit_boot
     * fails (-ETIME) and never sends AP ON / STARTEP / INITIALIZE; m1n1 rtkit_boot requires
     * HELLO first. Abort: fault, record NO_HELLO, send nothing after the INIT. */
    setup(&s, &c);
    s.hello = 0;
    CHECK(smc_client_start(&c, 1000000) != SMC_OK);
    CHECK(c.rtk.flags & RTK_F_NO_HELLO);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_NO_EPMAP);
    CHECK(s.nlog == 1); /* only SET_IOP_PWR(INIT) */

    /* firmware too new */
    setup(&s, &c);
    s.hello_min = 13;
    s.hello_max = 14;
    CHECK(smc_client_start(&c, 1000000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_VERSION);

    /* shared buffer outside SRAM */
    setup(&s, &c);
    s.shmem_override = 0x800000000ull;
    CHECK(smc_client_start(&c, 1000000) != SMC_OK);
    CHECK(c.rtk.fault == RTK_FAULT_SHMEM);
    setup(&s, &c);
    s.shmem_override = SRAM_BASE + SRAM_SIZE - 0x800u; /* 4 KiB would cross the end */
    CHECK(smc_client_start(&c, 1000000) != SMC_OK && c.rtk.fault == RTK_FAULT_SHMEM);

    /* nobody answers: bounded failure, latched TIMEOUT */
    setup(&s, &c);
    s.mute = 1;
    CHECK(smc_client_start(&c, 5000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_TIMEOUT);

    /* crash after the first command */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.crash_after_commands = 1;
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    {
        smc_u8 b[2];
        CHECK(smc_client_read(&c, smc_key_from_str("B0AV"), b, 2) != SMC_OK);
        CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_CRASHED);
    }
}

static void test_client_battery(int layout27)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    setup(&s, &c);
    sim_battery_keys(&s, layout27, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.key_count == 0x500u);
    CHECK(c.bcf0_size == (layout27 ? 1 : 4));
    /* AC-i, CHLS absent; everything else usable */
    CHECK(!(c.battery_usable & (1u << SMC_BK_ACI)) && !(c.battery_usable & (1u << SMC_BK_CHLS)));
    CHECK(c.battery_usable & (1u << SMC_BK_B0RM));
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(v.capacity == 23940u && v.full_charged_capacity == 47880u);
    CHECK(v.voltage == 12450u && v.rate == -9960 && v.state == SMC_CHG_DISCHARGING);
    CHECK(no_writes(&s));
}

static void test_client_timeout(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    smc_u8 b[2];
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.drop_next_reply = 2; /* the read and its one retry (0.1.0.21) */
    s.ndropped = 0;
    CHECK(smc_client_read(&c, smc_key_from_str("B0AV"), b, 2) == SMC_E_RESULT);
    CHECK(c.stats.timeouts == 2 && c.stats.retries_failed == 1);
    /* the late replies arrive now; the next command must not take them */
    sim_push(&s, SMC_ENDPOINT, s.dropped[0]);
    sim_push(&s, SMC_ENDPOINT, s.dropped[1]);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.id_mismatch == 2);
    /* three consecutive timeouts latch the client faulted: a failed read (2) and the next
     * read's first attempt (3); no retry once the session is faulted */
    s.drop_next_reply = 2;
    smc_client_read(&c, smc_key_from_str("B0AV"), b, 2);
    CHECK(c.rtk.phase == RTK_READY && c.consecutive_timeouts == 2);
    s.drop_next_reply = 1;
    smc_client_read(&c, smc_key_from_str("B0AV"), b, 2);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_TIMEOUT);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) != SMC_OK);
}

/* EXP2967: the polling thread is descheduled past the 500 ms deadline while the reply is already
 * in the FIFO. That is a reply, not a timeout: drain once more before declaring one. */
static void test_reply_after_preemption(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    smc_u8 b[2];
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.reply_delay_us = 100;      /* not visible at the first poll */
    s.preempt_us = 600000;       /* first stall: descheduled for 600 ms */
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.timeouts == 0 && c.consecutive_timeouts == 0);
    /* a reply that truly never comes is still a timeout (and so is its retry's) */
    s.drop_next_reply = 2;
    s.preempt_us = 600000;
    CHECK(smc_client_read(&c, smc_key_from_str("B0AV"), b, 2) == SMC_E_RESULT);
    CHECK(c.stats.timeouts == 2);
}

/* EXP2981 (0.1.0.21): an absent reply. One retry of a READ with a new id; the old id stays
 * outstanding, a late reply to it is counted and never matched; every timeout leaves a record. */
static void test_read_retry(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    const struct smc_timeout_record *r1, *r2;
    smc_u8 b[2];
    smc_u32 n0, i, irq0;
    smc_u8 id_first, id_retry;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);

    /* 1: one reply absent: the retry gets its own reply; no error, no consecutive count */
    n0 = s.nlog;
    irq0 = s.irq;
    s.drop_next_reply = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.timeouts == 1 && c.stats.retries_ok == 1 && c.stats.retries_failed == 0);
    CHECK(c.stats.timeouts_absent == 1 && c.stats.timeouts_tx == 0);
    CHECK(c.stats.errors == 0 && c.consecutive_timeouts == 0);
    CHECK(s.nlog == n0 + 2);                                   /* exactly one retry sent */
    id_first = smc_msg_id(s.log[n0].msg);
    id_retry = smc_msg_id(s.log[n0 + 1].msg);
    CHECK(id_first != id_retry);                               /* a new id */
    CHECK(c.ids.timed_out & (1u << id_first));                 /* the old id stays outstanding */
    r1 = smc_client_timeout_record(&c, 1);
    CHECK(r1 && r1->seq == 1 && r1->outcome == SMC_TO_RETRY_OK && r1->tx_written == 1);
    CHECK(r1->msg_type == SMC_MSG_READ_KEY && r1->key_class == 'B');
    CHECK((r1->a2i_at_timeout & SMC_MBOX_EMPTY) && (r1->i2a_at_timeout & SMC_MBOX_EMPTY));
    CHECK(r1->rx_since_send == 0 && r1->irq_since_send == 0 && s.irq == irq0 + 1);
    CHECK(r1->late_drained == 1); /* drain attempts: one, which found the FIFO empty (0 messages) */
    CHECK(r1->elapsed_us >= c.cmd_timeout_us && r1->tx_total > 0);
    /* the late reply of the first id arrives later: counted, frees the id, never matched */
    sim_push(&s, SMC_ENDPOINT, s.dropped_reply);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.id_mismatch == 1 && !(c.ids.timed_out & (1u << id_first)));

    /* 2: mutation check: the old id's reply, carrying another key's value, arrives during the
     * retry, ahead of the retry's own reply; the retry must take only its own */
    /* drop attempt 1, then inject its reply (another value) right before the retry's reply */
    s.drop_next_reply = 1;
    s.ndropped = 0;
    n0 = s.nlog;
    {
        smc_u32 mm0 = c.stats.id_mismatch;
        /* the sim pushes inject_before_reply before the next (retry) reply; build it from the
         * id the first attempt will use: the client allocates ids round-robin */
        smc_u8 next_id = c.ids.next;
        s.inject_before_reply = ((smc_u64)next_id << 12) | ((smc_u64)1 << 16) | ((smc_u64)0x77u << 32);
        CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
        CHECK(smc_msg_id(s.log[n0].msg) == next_id && smc_msg_id(s.log[n0 + 1].msg) != next_id);
        CHECK(b[0] == 50);                                     /* not 0x77 */
        CHECK(c.stats.id_mismatch == mm0 + 1);
    }

    /* 3: both replies absent: one failed read, two records, the retry marked as such */
    s.drop_next_reply = 2;
    CHECK(smc_client_read(&c, smc_key_from_str("B0AV"), b, 2) == SMC_E_RESULT);
    CHECK(c.stats.retries_failed == 1 && c.stats.errors == 1);
    r1 = smc_client_timeout_record(&c, c.stats.timeouts - 1);
    r2 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(r1 && r2 && r1->outcome == SMC_TO_RETRY_FAILED && r2->outcome == SMC_TO_IS_RETRY);
    CHECK(c.consecutive_timeouts == 2 && c.rtk.phase == RTK_READY);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    CHECK(c.consecutive_timeouts == 0);

    /* 4: our message never taken (A2I not empty at the timeout): a TX defect, not "absent" */
    i = c.stats.timeouts_tx;
    s.a2i_hold = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK); /* the retry works */
    r1 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(c.stats.timeouts_tx == i + 1 && r1 && r1->tx_written == 1);
    CHECK(!(r1->a2i_at_timeout & SMC_MBOX_EMPTY) && r1->outcome == SMC_TO_RETRY_OK);

    /* 5: A2I full to the deadline: never written; the retry is also blocked */
    i = c.stats.timeouts_tx;
    s.a2i_full = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_E_RESULT);
    s.a2i_full = 0;
    r2 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(c.stats.timeouts_tx == i + 2 && r2 && r2->tx_written == 0 && r2->outcome == SMC_TO_IS_RETRY);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);

    /* 6: only READ_KEY is retried: key-by-index is not */
    s.drop_next_reply = 1;
    n0 = s.nlog;
    {
        smc_key k;
        CHECK(smc_client_key_by_index(&c, 0, &k) != SMC_OK);
    }
    CHECK(s.nlog == n0 + 1);
    r1 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(r1 && r1->outcome == SMC_TO_NOT_RETRIED && r1->key_class == 0);
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);

    /* 7: the ring keeps the last SMC_TIMEOUT_RECORDS */
    CHECK(smc_client_timeout_record(&c, 1) == 0 || c.stats.timeouts <= SMC_TIMEOUT_RECORDS);
    CHECK(no_writes(&s));
}

#define A2I_CNT(w) (((w) >> 20) & 15u)
/* 0.1.0.22 (EXP2995): the retry discriminator. Case A: the original was taken by the SMC and
 * never answered -> probe A2I empty, retry written into an empty FIFO. Case B: the original is
 * still queued when the retry is written -> probe FIFOCNT 1, retry_a2i_after FIFOCNT 2, and at
 * the retry's reply FIFOCNT 0 (both drained, only the retry answered). */
static void test_retry_discriminator(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    const struct smc_timeout_record *r1;
    smc_u8 b[2];
    smc_u32 rx0;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);

    /* a normal read leaves a snapshot and the "last answered" baseline */
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    CHECK(c.last_cmd.reply_us > 0 && (c.last_cmd.a2i_reply & SMC_MBOX_EMPTY));
    CHECK(c.ok_t != 0 && (c.ok_a2i & 1u) && (c.ok_i2a & SMC_MBOX_EMPTY));
    CHECK(c.last_cmd.full_wait_us == 0);

    /* A2I full for 300 us: the wait is measured */
    s.a2i_full_until = s.now + 300;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    CHECK(c.last_cmd.full_wait_us >= 280 && c.last_cmd.write_us >= c.last_cmd.full_wait_us);
    s.a2i_full_until = 0;

    /* Case A: consumed, never answered */
    s.drop_next_reply = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    r1 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(r1 && r1->outcome == SMC_TO_RETRY_OK);
    CHECK(r1->probe_delay_us >= SMC_RETRY_PROBE_US);
    CHECK((r1->probe_a2i & SMC_MBOX_EMPTY) && A2I_CNT(r1->probe_a2i) == 0);
    CHECK(r1->probe_i2a & SMC_MBOX_EMPTY);
    CHECK(r1->retry_reply_us > 0 && (r1->retry_a2i_reply & SMC_MBOX_EMPTY));
    CHECK(r1->prev_ok_age_us != 0xffffffffu && (r1->a2i_prev_ok & 1u));
    CHECK(r1->full_wait_us == 0 && r1->write_us < c.cmd_timeout_us);

    /* Case B: the original still queued when the retry is written */
    rx0 = c.stats.received;
    s.a2i_hold = 1;
    s.a2i_defer = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    r1 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(r1 && r1->outcome == SMC_TO_RETRY_OK && r1->tx_written == 1);
    CHECK(A2I_CNT(r1->a2i_after) == 1 && A2I_CNT(r1->a2i_at_timeout) == 1);
    CHECK(A2I_CNT(r1->probe_a2i) == 1 && !(r1->probe_a2i & SMC_MBOX_EMPTY));
    CHECK(A2I_CNT(r1->retry_a2i_before) == 1);
    CHECK(A2I_CNT(r1->retry_a2i_after) == 2);
    CHECK(A2I_CNT(r1->retry_a2i_reply) == 0 && (r1->retry_a2i_reply & SMC_MBOX_EMPTY));
    CHECK(c.stats.received == rx0 + 1); /* only the retry was answered */

    /* Case C: still queued at the timeout, taken by the SMC during the probe window, never
     * answered: the probe sees A2I empty although the timeout saw FIFOCNT 1 */
    s.a2i_hold = 1;
    s.a2i_take_held_at = s.now + c.cmd_timeout_us + SMC_RETRY_PROBE_US / 2;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    r1 = smc_client_timeout_record(&c, c.stats.timeouts);
    CHECK(r1 && A2I_CNT(r1->a2i_at_timeout) == 1);
    CHECK((r1->probe_a2i & SMC_MBOX_EMPTY) && A2I_CNT(r1->retry_a2i_before) == 0);
    CHECK(no_writes(&s));
}

/* 0.1.0.23 (EXP2995 V1): the reply deadline starts when the write has landed. A thread
 * descheduled between the A2I control read and the write must still give the SMC its full
 * window; one descheduled after the write still gets a served reply through the late drain. */
static void test_deadline_after_write(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    smc_u8 b[2];
    smc_u32 t0;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.reply_delay_us = 1000; /* the SMC answers 1 ms after the write */

    /* V1: 2 s between the control read and the write */
    t0 = c.stats.timeouts;
    s.preempt_on_write_us = 2000000;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.timeouts == t0);
    CHECK(c.last_cmd.write_us >= 2000000 && c.last_cmd.reply_us >= c.last_cmd.write_us + 1000);

    /* V2: 2 s after the write (first poll stall): the late drain takes the waiting reply */
    s.preempt_us = 2000000;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK && b[0] == 50);
    CHECK(c.stats.timeouts == t0);

    /* an absent reply still times out cmd_timeout_us after the write, not before */
    s.preempt_on_write_us = 2000000;
    s.drop_next_reply = 1;
    CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK); /* retry answers */
    {
        const struct smc_timeout_record *r = smc_client_timeout_record(&c, c.stats.timeouts);
        CHECK(r && r->write_us >= 2000000);
        CHECK(r->elapsed_us - r->write_us >= c.cmd_timeout_us); /* the SMC had the full window */
        CHECK(r->key == smc_key_from_str("BUIC") && r->send_us > 0);
        CHECK(r->retry_offset_us >= r->elapsed_us && r->caller == SMC_CALLER_UNKNOWN);
    }
    s.reply_delay_us = 0;
    CHECK(no_writes(&s));
}

/* Review findings 2, 3, 9, 11 (RED before the fix). */
static void test_review_fixes(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    smc_u8 b[2];
    int i;
    smc_u32 x;
    /* 2: sixteen non-consecutive timeouts whose late replies arrive must not exhaust ids */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    for (i = 0; i < 40; i++) {
        s.drop_next_reply = 2;
        s.ndropped = 0;
        CHECK(smc_client_read(&c, smc_key_from_str("B0AV"), b, 2) != SMC_OK);
        sim_push(&s, SMC_ENDPOINT, s.dropped[0]);
        sim_push(&s, SMC_ENDPOINT, s.dropped[1]);
        CHECK(smc_client_read(&c, smc_key_from_str("BUIC"), b, 1) == SMC_OK);
    }
    CHECK(c.rtk.phase == RTK_READY && c.ids.outstanding == 0);
    /* 3: a float-typed key with the right size is not used as an integer */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    for (x = 0; x < s.nkeys; x++)
        if (s.keys[x].key == smc_key_from_str("B0AP"))
            s.keys[x].type = smc_key_from_str("flt ");
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(!(c.battery_usable & (1u << SMC_BK_B0AP)) && (c.battery_usable & (1u << SMC_BK_B0AV)));
    CHECK(smc_type_is_integer(SMC_TYPE_UI16, 0) && smc_type_is_integer(SMC_TYPE_HEX, 0));
    CHECK(smc_type_is_integer(SMC_TYPE_SI16, 0) && smc_type_is_integer(SMC_TYPE_SI16, 1));
    CHECK(!smc_type_is_integer(SMC_TYPE_FLT, 1) && !smc_type_is_integer(SMC_TYPE_CH8, 0));
    /* 9: a refused crashlog buffer request repeated is not a crash */
    {
        struct rtk_state st;
        struct rtk_out o;
        rtk_init(&st, SRAM_BASE, SRAM_SIZE);
        st.phase = RTK_READY;
        o.count = 0;
        rtk_receive(&st, RTK_EP_CRASHLOG, (1ull << 52), &o);
        rtk_receive(&st, RTK_EP_CRASHLOG, (1ull << 52), &o);
        CHECK(st.phase == RTK_READY);
        rtk_receive(&st, RTK_EP_CRASHLOG, (1ull << 52) | (1ull << 44) | (SRAM_BASE + 0x8000u), &o);
        CHECK(st.phase == RTK_READY);
        rtk_receive(&st, RTK_EP_CRASHLOG, (1ull << 52), &o);
        CHECK(st.phase == RTK_FAULT && st.fault == RTK_FAULT_CRASHED);
    }
    /* 8: a fault in the middle of the probe is reported */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.crash_after_commands = 3;
    CHECK(smc_client_probe_battery(&c) != SMC_OK);
    /* 12: msg1 above 0xff is truncated like Asahi, not dropped */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.drop_next_reply = 1;
    smc_client_read(&c, smc_key_from_str("BUIC"), b, 1);
    sim_push(&s, SMC_ENDPOINT, s.dropped_reply);
    s.i2a1[(s.i2a_head + s.i2a_count - 1) % SIM_Q] |= 0x100u;
    smc_client_service(&c, 4);
    CHECK(c.stats.mbox_ep_high == 1 && c.stats.id_mismatch == 1 && c.ids.outstanding == 0);
}

/* Live attach (architect review): only SMC reads, never an RTKit management message. */
static int mgmt_messages(const struct sim_smc *s)
{
    smc_u32 i, n = 0;
    for (i = 0; i < s->nlog; i++)
        if (s->log[i].ep != SMC_ENDPOINT || smc_msg_cmd(s->log[i].msg) != SMC_MSG_READ_KEY)
            n++;
    return (int)n;
}

static void test_live_attach(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    smc_u8 b[8];
    struct smc_key_info info;
    /* live endpoint: battery readable with reads only, no mgmt, no INITIALIZE, no quiesce */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_attach_live(&c, 500000) == SMC_OK);
    CHECK(smc_client_is_live(&c) && c.key_count == 0x500u && c.rtk.shmem == 0);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.bcf0_size == 1);
    CHECK(c.battery_usable & (1u << SMC_BK_B0AV));
    CHECK(!(c.battery_usable & (1u << SMC_BK_CHNC))); /* 8 bytes: needs the shared buffer */
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(v.capacity == 23940u && v.state == SMC_CHG_DISCHARGING);
    CHECK(smc_client_read(&c, smc_key_from_str("CHNC"), b, 8) == SMC_E_INVAL);
    CHECK(smc_client_key_info(&c, smc_key_from_str("B0AV"), &info) == SMC_E_INVAL);
    CHECK(smc_client_quiesce(&c, 100000) == SMC_OK); /* no-op: not our session */
    CHECK(mgmt_messages(&s) == 0);
    CHECK(no_writes(&s));
    /* older layout: BCF0 is 4 bytes, found by the second read */
    setup(&s, &c);
    sim_battery_keys(&s, 0, 1, 1);
    CHECK(smc_client_attach_live(&c, 500000) == SMC_OK && smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.bcf0_size == 4 && mgmt_messages(&s) == 0);
    /* not live: exactly one READ was sent, phase back to IDLE, nothing else */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.require_wake = 1;
    CHECK(smc_client_attach_live(&c, 500000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_IDLE && s.nlog == 1 && mgmt_messages(&s) == 0);
    /* a full wake afterwards still works, and only a woken session is quiesced */
    CHECK(smc_client_start(&c, 1000000) == SMC_OK && (c.rtk.flags & RTK_F_WOKEN));
    CHECK(smc_client_quiesce(&c, 100000) == SMC_OK && c.rtk.phase == RTK_QUIESCED);
}

/* ---- PWR-E1 / B3: interrupt-mode receive ring and lid/button state ---- */
static struct smc_ring isr_ring;
static struct sim_smc *isr_sim;
static smc_u32 (*isr_r32)(void *, smc_u32);
static smc_u64 (*isr_r64)(void *, smc_u32);
static smc_u32 isr_runs;

/* Emulates the Windows recv op: the ISR (drain under the interrupt lock) then a pop. */
static int ring_recv(void *ctx, smc_u64 *m0, smc_u64 *m1)
{
    (void)ctx;
    if (smc_ring_drain_mbox(&isr_ring, isr_sim, isr_r32, isr_r64, SMC_RING_SIZE))
        isr_runs++;
    return smc_ring_pop(&isr_ring, m0, m1);
}

static void setup_irq(struct sim_smc *s, struct smc_client *c)
{
    struct smc_platform p;
    sim_init(s, SRAM_BASE);
    sim_platform(s, &p);
    isr_sim = s;
    isr_r32 = p.read32;
    isr_r64 = p.read64;
    smc_ring_init(&isr_ring);
    isr_runs = 0;
    p.recv = ring_recv;
    smc_client_init(c, &p, SRAM_BASE, SRAM_SIZE);
}

static void test_ring(void)
{
    struct smc_ring r;
    smc_u64 a, b;
    smc_u32 i;
    smc_ring_init(&r);
    CHECK(!smc_ring_pop(&r, &a, &b));
    smc_ring_push(&r, 1, 0x20);
    smc_ring_push(&r, 2, 0x20);
    CHECK(smc_ring_pop(&r, &a, &b) && a == 1 && b == 0x20);
    CHECK(smc_ring_pop(&r, &a, &b) && a == 2);
    CHECK(!smc_ring_pop(&r, &a, &b));
    /* full: the oldest is dropped and counted, order kept, never refuses (level line) */
    for (i = 0; i < SMC_RING_SIZE + 3u; i++)
        smc_ring_push(&r, i, 0);
    CHECK(r.count == SMC_RING_SIZE && r.dropped == 3u);
    CHECK(smc_ring_pop(&r, &a, &b) && a == 3u);
}

static void test_client_irq_mode(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    smc_u32 id;
    /* identical results through the ISR ring: attach, probe, poll */
    setup_irq(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_attach_live(&c, 500000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK && c.bcf0_size == 1);
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(v.capacity == 23940u && v.state == SMC_CHG_DISCHARGING);
    CHECK(isr_runs > 0 && isr_ring.dropped == 0 && isr_ring.count == 0);
    CHECK(mgmt_messages(&s) == 0 && no_writes(&s));
    /* a notification that arrives between commands reaches the event ring via the ISR ring */
    sim_push(&s, 0x20, ((smc_u64)0x72030100u << 32) | SMC_MSG_NOTIFICATION);
    smc_client_service(&c, 8);
    CHECK(smc_client_pop_event(&c, &id) && id == 0x72030100u);
}

static void test_buttons(void)
{
    struct smc_buttons b;
    struct smc_event ev;
    /* caps follow key presence (desktop: power key only) */
    smc_buttons_init(&b, 0, 1);
    CHECK(smc_buttons_caps(&b, 1) == 0);
    CHECK(smc_buttons_caps(&b, 0) == (SMC_SYS_BUTTON_POWER | SMC_SYS_BUTTON_WAKE));
    smc_buttons_poll(&b, 1, 1, 1, 0, 0);
    CHECK(smc_buttons_take(&b, 1) == 0); /* no lid: nothing reported */

    smc_buttons_init(&b, 1, 1);
    CHECK(smc_buttons_caps(&b, 1) == SMC_SYS_BUTTON_LID);
    /* first poll: INITIAL lid word; the key held at start is a baseline, not a press */
    smc_buttons_poll(&b, 1, 0, 1, 1, 0);
    CHECK(smc_buttons_take(&b, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_INITIAL | SMC_SYS_BUTTON_LID_OPEN));
    CHECK(smc_buttons_take(&b, 0) == 0);
    CHECK(smc_buttons_take(&b, 1) == 0); /* taken once */
    /* release, press: one POWER word on the rising edge */
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    smc_buttons_poll(&b, 1, 0, 1, 1, 0);
    smc_buttons_poll(&b, 1, 0, 1, 1, 0); /* still held: no repeat */
    CHECK(smc_buttons_take(&b, 0) == SMC_SYS_BUTTON_POWER && b.pwr_presses == 1);
    /* lid close: CHANGED|CLOSED; a repeat of the same state is silent */
    smc_buttons_poll(&b, 1, 1, 1, 1, 0);
    smc_buttons_poll(&b, 1, 1, 1, 1, 0);
    CHECK(smc_buttons_take(&b, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_CLOSED));
    CHECK(b.lid_changes == 1);
    /* a press while in low-power idle is a wake */
    smc_buttons_poll(&b, 1, 1, 1, 0, 1);
    smc_buttons_poll(&b, 1, 1, 1, 1, 1);
    CHECK(smc_buttons_take(&b, 0) == SMC_SYS_BUTTON_WAKE);
    /* a failed read changes nothing */
    smc_buttons_poll(&b, 0, 0, 0, 0, 0);
    CHECK(smc_buttons_take(&b, 1) == 0 && smc_buttons_take(&b, 0) == 0);
    /* B2 events feed the same state: lid open event, power key down/up */
    smc_event_decode(0x72030000u, &ev);
    smc_buttons_event(&b, &ev, 0);
    CHECK(smc_buttons_take(&b, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_OPEN));
    smc_event_decode(0x72010100u, &ev); /* key up (state from the poll was "down") */
    smc_buttons_event(&b, &ev, 0);
    smc_event_decode(0x72010101u, &ev);
    smc_buttons_event(&b, &ev, 0);
    CHECK(smc_buttons_take(&b, 0) == SMC_SYS_BUTTON_POWER);
    /* held-long (SMC forced off) and supply events do not touch button state */
    smc_event_decode(0x72010001u, &ev);
    smc_buttons_event(&b, &ev, 0);
    smc_event_decode(0x71130001u, &ev);
    smc_buttons_event(&b, &ev, 0);
    CHECK(smc_buttons_take(&b, 0) == 0 && smc_buttons_take(&b, 1) == 0);
    /* 0.1.0.24, lid by poll: one odd read must not put the machine to sleep. A new state counts
     * only when two reads in a row agree; a failed read between them keeps the candidate. */
    smc_buttons_init(&b, 1, 1);
    smc_buttons_poll(&b, 1, 0, 0, 0, 0);
    (void)smc_buttons_take(&b, 1);
    smc_buttons_poll(&b, 1, 1, 0, 0, 0); /* glitch */
    smc_buttons_poll(&b, 1, 0, 0, 0, 0);
    CHECK(smc_buttons_take(&b, 1) == 0 && b.lid_changes == 0 && b.lid.closed == 0);
    smc_buttons_poll(&b, 1, 1, 0, 0, 0);
    CHECK(smc_buttons_take(&b, 1) == 0);
    smc_buttons_poll(&b, 0, 0, 0, 0, 0);
    smc_buttons_poll(&b, 1, 7, 0, 0, 0); /* any non-zero value is closed (Asahi) */
    CHECK(smc_buttons_take(&b, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_CLOSED));
    CHECK(b.lid_changes == 1);
    /* the first reading is taken as it is: INITIAL, closed included */
    smc_buttons_init(&b, 1, 0);
    smc_buttons_poll(&b, 1, 1, 0, 0, 0);
    CHECK(smc_buttons_take(&b, 1) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_INITIAL | SMC_SYS_BUTTON_LID_CLOSED));

    /* 0.1.0.24, one Windows device for both buttons (pdc.sys knows only GUID_DEVICE_SYS_BUTTON):
     * the ButtonsEnabled mask selects what is read and what Windows is told. */
    CHECK(smc_buttons_mask_valid(0) && smc_buttons_mask_valid(SMC_BTN_LID) &&
          smc_buttons_mask_valid(SMC_BTN_LID | SMC_BTN_PWR) && smc_buttons_mask_valid(SMC_BTN_OBSERVE));
    CHECK(!smc_buttons_mask_valid(8) && !smc_buttons_mask_valid(0x100));
    CHECK(!smc_buttons_mask_valid(SMC_BTN_OBSERVE | SMC_BTN_LID)); /* observe reports nothing */
    CHECK(smc_buttons_reads_lid(SMC_BTN_LID) && !smc_buttons_reads_pwr(SMC_BTN_LID));
    CHECK(smc_buttons_reads_lid(SMC_BTN_OBSERVE) && smc_buttons_reads_pwr(SMC_BTN_OBSERVE));
    smc_buttons_init(&b, 1, 1);
    CHECK(smc_buttons_device_caps(&b, SMC_BTN_LID) == SMC_SYS_BUTTON_LID);
    CHECK(smc_buttons_device_caps(&b, SMC_BTN_LID | SMC_BTN_PWR) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_POWER | SMC_SYS_BUTTON_WAKE));
    CHECK(smc_buttons_device_caps(&b, SMC_BTN_OBSERVE) == 0);
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    smc_buttons_poll(&b, 1, 0, 1, 1, 0); /* a press while only the lid is reported */
    CHECK(smc_buttons_device_take(&b, SMC_BTN_OBSERVE) == 0);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_INITIAL | SMC_SYS_BUTTON_LID_OPEN));
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID) == 0);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID | SMC_BTN_PWR) == SMC_SYS_BUTTON_POWER);
    /* close and open between two takes: Windows already has "open"; a repeated state would make
     * pdc.sys mark the lid unreliable, so nothing is reported */
    smc_buttons_poll(&b, 1, 1, 1, 0, 0);
    smc_buttons_poll(&b, 1, 1, 1, 0, 0);
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    CHECK(b.lid_changes == 2);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID) == 0);
    /* close, taken, open: both reported */
    smc_buttons_poll(&b, 1, 1, 1, 0, 0);
    smc_buttons_poll(&b, 1, 1, 1, 0, 0);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_CLOSED));
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    smc_buttons_poll(&b, 1, 0, 1, 0, 0);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_LID) ==
          (SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED | SMC_SYS_BUTTON_LID_OPEN));
    /* 0.1.0.25, INF default mask 2. As AppleSmcButtonsProbeLocked: MSLD is not read, no lid. */
    CHECK(smc_buttons_mask_valid(SMC_BTN_PWR));
    CHECK(smc_buttons_reads_pwr(SMC_BTN_PWR) && !smc_buttons_reads_lid(SMC_BTN_PWR));
    /* key held across a boot or device restart: no press, held or released */
    smc_buttons_init(&b, 0, 1);
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    CHECK(smc_buttons_device_caps(&b, SMC_BTN_PWR) == (SMC_SYS_BUTTON_POWER | SMC_SYS_BUTTON_WAKE));
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    smc_buttons_poll(&b, 0, 0, 0, 0, 0); /* a failed read is not a release */
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    CHECK(!smc_buttons_device_pending(&b, SMC_BTN_PWR) && b.pwr_presses == 0);
    smc_buttons_poll(&b, 0, 0, 1, 0, 0);
    CHECK(!smc_buttons_device_pending(&b, SMC_BTN_PWR) && b.pwr_presses == 0);
    /* the next real press is reported once; a lid event never is */
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    smc_event_decode(0x72030100u, &ev);
    smc_buttons_event(&b, &ev, 0);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_PWR) == SMC_SYS_BUTTON_POWER && b.pwr_presses == 1);
    CHECK(smc_buttons_device_take(&b, SMC_BTN_PWR) == 0 && b.lid_changes == 0);
    /* a restart drops a word that nobody took */
    smc_buttons_poll(&b, 0, 0, 1, 0, 0);
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    CHECK(smc_buttons_device_pending(&b, SMC_BTN_PWR));
    smc_buttons_init(&b, 0, 1);
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    CHECK(!smc_buttons_device_pending(&b, SMC_BTN_PWR));
    /* first read failed: no button until the next start, and no false press */
    smc_buttons_init(&b, 0, 0);
    smc_buttons_poll(&b, 0, 0, 0, 0, 0);
    smc_buttons_poll(&b, 0, 0, 1, 1, 0);
    CHECK(smc_buttons_device_caps(&b, SMC_BTN_PWR) == 0 && !smc_buttons_device_pending(&b, SMC_BTN_PWR));
    /* MSLD/bHLD are the keys Asahi macsmc-input reads */
    CHECK(SMC_KEY_MSLD == smc_key_from_str("MSLD") && SMC_KEY_BHLD == smc_key_from_str("bHLD"));
}

/* review-applesmc-0105 #4: a reply left in the FIFO/ring by a previous session must not satisfy
 * the first command of a new one (ids restart at 1 / 15 after smc_client_init). */
static void test_stale_reply_discarded(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    /* a stale #KEY-shaped reply (id 15, size 4) waiting, endpoint silent now */
    setup(&s, &c);
    s.require_wake = 1;
    sim_push(&s, 0x20, (smc_u64)0 | ((smc_u64)15 << 12) | ((smc_u64)4 << 16) | ((smc_u64)0x00000500u << 32));
    CHECK(smc_client_attach_live(&c, 200000) != SMC_OK);   /* not a false live attach */
    CHECK(c.rtk.phase == RTK_IDLE && !(c.rtk.flags & RTK_F_LIVE));
    CHECK(c.stats.discarded == 1);
    /* the same through the interrupt ring (left over by the ISR) */
    setup_irq(&s, &c);
    s.require_wake = 1;
    smc_ring_push(&isr_ring, (smc_u64)0 | ((smc_u64)15 << 12) | ((smc_u64)4 << 16), 0x20);
    CHECK(smc_client_attach_live(&c, 200000) != SMC_OK);
    CHECK(c.stats.discarded == 1 && isr_ring.count == 0);
    /* a healthy live endpoint still attaches after the discard */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sim_push(&s, 0x20, (smc_u64)0 | ((smc_u64)3 << 12) | ((smc_u64)4 << 16));
    CHECK(smc_client_attach_live(&c, 500000) == SMC_OK && c.key_count == 0x500u);
    CHECK(c.stats.discarded == 1 && mgmt_messages(&s) == 0 && no_writes(&s));
}

/* re-review N1: messages waiting before a session's first command include RTKit system
 * requests that must be echoed (Asahi rtkit.c syslog/ioreport: "must be ACKed or the
 * co-processor will hang"); only stale SMC-endpoint replies may be dropped. */
static int echoes(const struct sim_smc *s, smc_u8 ep, smc_u64 msg)
{
    smc_u32 i, n = 0;
    for (i = 0; i < s->nlog; i++)
        if (s->log[i].ep == ep && s->log[i].msg == msg)
            n++;
    return (int)n;
}

static void test_pending_system_requests_acked(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    const smc_u64 log_req = ((smc_u64)5 << 52) | 0x07u;   /* SYSLOG_LOG, index 7 */
    const smc_u64 ior_req = ((smc_u64)0x8 << 52) | 0x1234u; /* IOREPORT type 0x8 */
    const smc_u64 notif = ((smc_u64)0x72030100u << 32) | SMC_MSG_NOTIFICATION;
    smc_u32 id;
    int irq;
    for (irq = 0; irq < 2; irq++) {
        if (irq)
            setup_irq(&s, &c);
        else
            setup(&s, &c);
        sim_battery_keys(&s, 1, 0, 0);
        sim_push(&s, RTK_EP_SYSLOG, log_req);
        sim_push(&s, 0x20, (smc_u64)0 | ((smc_u64)15 << 12) | ((smc_u64)4 << 16)); /* stale reply */
        sim_push(&s, RTK_EP_IOREPORT, ior_req);
        sim_push(&s, 0x20, notif);
        CHECK(smc_client_attach_live(&c, 500000) == SMC_OK && c.key_count == 0x500u);
        CHECK(echoes(&s, RTK_EP_SYSLOG, log_req) == 1);   /* acked: pure echo on ep 2 */
        CHECK(echoes(&s, RTK_EP_IOREPORT, ior_req) == 1); /* acked: pure echo on ep 4 */
        CHECK(c.stats.discarded == 1);                    /* only the stale SMC reply */
        CHECK(smc_client_pop_event(&c, &id) && id == 0x72030100u); /* notification kept */
        /* nothing else: no management message, no SMC write, the probe read only */
        CHECK(no_writes(&s) && mgmt_messages(&s) == 2);
    }
}

/* re-review 0.1.0.7 N1a: a fault raised by a message waiting before the session must not be
 * masked by attach_live; a stale MGMT message (e.g. the late HELLO of an earlier timed-out
 * wake) is not this session's and is count-only. */
static void test_sweep_fault_not_masked(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    const smc_u64 crash = ((smc_u64)1 << 52) | ((smc_u64)1 << 44) | (SRAM_BASE + 0x4000u);
    /* stale HELLO waiting: ignored (counted), live attach proceeds, no fault, no reply sent */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sim_push(&s, RTK_EP_MGMT, rtk_mgmt(RTK_MGMT_HELLO, 11u | (12u << 16)));
    CHECK(smc_client_attach_live(&c, 500000) == SMC_OK);
    CHECK(c.rtk.fault == RTK_FAULT_NONE && c.stats.sweep_mgmt == 1);
    CHECK(mgmt_messages(&s) == 0);
    /* crashlog buffer + crash waiting: attach refuses and the fault stays visible */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sim_push(&s, RTK_EP_CRASHLOG, crash);
    sim_push(&s, RTK_EP_CRASHLOG, crash);
    CHECK(smc_client_attach_live(&c, 500000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_CRASHED);
    CHECK(s.nlog == 0); /* not even the probe was sent */
    /* a crash during the probe wait is not overwritten by the failure path either */
    setup(&s, &c);
    s.require_wake = 1; /* probe unanswered */
    sim_push(&s, RTK_EP_CRASHLOG, crash); /* buffer only: no fault in the sweep */
    CHECK(smc_client_attach_live(&c, 200000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_IDLE); /* plain timeout: back to IDLE as before */
    /* the wake path refuses after a faulting sweep with the fault kept */
    setup(&s, &c);
    sim_push(&s, RTK_EP_CRASHLOG, crash);
    sim_push(&s, RTK_EP_CRASHLOG, crash);
    CHECK(smc_client_start(&c, 200000) != SMC_OK);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_CRASHED && s.nlog == 0);
}

/* wake-path review D1: a session this driver woke is never left awake and unserviced. */
static int sent_mgmt(const struct sim_smc *s, smc_u32 type, smc_u32 state)
{
    smc_u32 i;
    int n = 0;
    for (i = 0; i < s->nlog; i++)
        if (s->log[i].ep == RTK_EP_MGMT && rtk_mgmt_type(s->log[i].msg) == type &&
            (s->log[i].msg & 0xffffu) == state)
            n++;
    return n;
}

static void test_woken_session_never_abandoned(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    const smc_u64 log_req = ((smc_u64)5 << 52) | 0x03u;
    smc_u8 b[4];
    int i;
    /* (a) INITIALIZE fails after AP ON (shared buffer outside SRAM): quiesce at once, as Asahi's
     * devm action does on a failed probe after the wake (macsmc.c:394-401, :436); the fault
     * stays recorded. */
    setup(&s, &c);
    s.shmem_override = 0x800000000ull;
    CHECK(smc_client_start(&c, 1000000) != SMC_OK);
    CHECK(c.rtk.fault == RTK_FAULT_SHMEM);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_AP_PWR, RTK_PWR_QUIESCED) == 1);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_QUIESCED) == 1);
    CHECK(c.rtk.phase == RTK_QUIESCED && !smc_client_owns_session(&c));
    /* (b) a client fault after a good wake (three command time-outs): syslog/ioreport keep being
     * acked (Asahi rtkit.c:489, :412-415 have no SMC-state condition), service continues, and
     * the teardown quiesce works from the fault. */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    s.mute = 1;
    for (i = 0; i < 3; i++)
        (void)smc_client_read(&c, smc_key_from_str("B0AV"), b, 2);
    CHECK(c.rtk.phase == RTK_FAULT && c.rtk.fault == RTK_FAULT_TIMEOUT);
    CHECK(smc_client_owns_session(&c) && smc_client_needs_service(&c));
    s.mute = 0;
    sim_push(&s, RTK_EP_SYSLOG, log_req);
    smc_client_service(&c, 8);
    CHECK(echoes(&s, RTK_EP_SYSLOG, log_req) == 1);
    CHECK(smc_client_quiesce(&c, 1000000) == SMC_OK && c.rtk.phase == RTK_QUIESCED);
    CHECK(c.rtk.fault == RTK_FAULT_TIMEOUT); /* still visible after the quiesce */
    /* (c) after a crash nothing is sent any more (the SMC reboots the machine itself) */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.crash_after_commands = 1;
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    (void)smc_client_read(&c, smc_key_from_str("B0AV"), b, 2);
    smc_client_service(&c, 8);
    CHECK(c.rtk.fault == RTK_FAULT_CRASHED && !smc_client_needs_service(&c));
    CHECK(smc_client_quiesce(&c, 100000) != SMC_OK);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_AP_PWR, RTK_PWR_QUIESCED) == 0);
}

/* wake-path review D2: a late reply to an earlier live probe (id 15, not an SRAM address) that
 * arrives after STARTEP(0x20) is not the INITIALIZE buffer address. */
static void test_late_probe_reply_not_shmem(void)
{
    struct rtk_state st;
    struct rtk_out o;
    const smc_u64 probe_reply = ((smc_u64)0x00000500u << 32) | (4u << 16) | (15u << 12);
    rtk_init(&st, SRAM_BASE, SRAM_SIZE);
    st.phase = RTK_INIT_SENT;
    o.count = 0;
    CHECK(rtk_receive(&st, 0x20, probe_reply, &o) == 0);
    CHECK(st.phase == RTK_INIT_SENT && (st.flags & RTK_F_STALE_PROBE) && o.count == 0);
    CHECK(rtk_receive(&st, 0x20, SRAM_BASE + 0x1000u, &o) == 0);
    CHECK(st.phase == RTK_READY && st.shmem == SRAM_BASE + 0x1000u);
    /* anything else outside SRAM still faults */
    rtk_init(&st, SRAM_BASE, SRAM_SIZE);
    st.phase = RTK_INIT_SENT;
    CHECK(rtk_receive(&st, 0x20, 0x800000000ull, &o) == 0 && st.fault == RTK_FAULT_SHMEM);
}

/* wake-path review D4: budgets per stage as the references (Asahi rtkit.c 1 s per EPMAP / IOP
 * ack / AP ack, macsmc.c 500 ms for INITIALIZE; quiesce 1 s per ack). A slow but complete
 * handshake of ~2.4 s succeeds; one stage over 1 s fails. */
static void test_wake_budgets(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.reply_delay_us = 300000; /* every firmware message 0.3 s late: ~1.8 s for the wake */
    CHECK(smc_client_start(&c, SMC_WAKE_STAGE_US) == SMC_OK);
    setup(&s, &c);
    s.reply_delay_us = 1200000; /* a stage over 1 s */
    CHECK(smc_client_start(&c, SMC_WAKE_STAGE_US) != SMC_OK && c.rtk.fault == RTK_FAULT_TIMEOUT);
}

/* EXP2734 (W0): 27 keys checked, 17 usable, 8 refused by the key-info gate, 2 absent; BCF0
 * unusable -> bcf0_size 0 -> B0RM unusable; BNCB unusable -> relative mode. Asahi reads these
 * keys by size only. The gate must accept what Asahi reads, record why a key is refused, and
 * the capacity must reach real units whenever the inputs Asahi uses are present. */
static void set_key(struct sim_smc *s, const char *k, const char *type, smc_u8 flags)
{
    smc_u32 x;
    for (x = 0; x < s->nkeys; x++)
        if (s->keys[x].key == smc_key_from_str(k)) {
            if (type)
                s->keys[x].type = smc_key_from_str(type);
            s->keys[x].flags = flags;
        }
}

static void drop_key(struct sim_smc *s, const char *k)
{
    smc_u32 x;
    for (x = 0; x < s->nkeys; x++)
        if (s->keys[x].key == smc_key_from_str(k)) {
            s->keys[x] = s->keys[s->nkeys - 1];
            s->nkeys--;
            return;
        }
}

static void test_w0_key_gate(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    smc_u8 R = SMC_KEYFLAG_READ, F = SMC_KEYFLAG_FUNCTION;
    smc_u32 x;
    /* 1: a readable function key (BCF0, Asahi: "reading status once" enables notifications)
     *    and signed-declared counters (BNCB si8, B0RM si16) are usable */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    set_key(&s, "BCF0", NULL, R | F);
    set_key(&s, "BNCB", "si8 ", R);
    set_key(&s, "B0RM", "si16", R);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.bcf0_size == 1);
    CHECK(c.battery_usable & (1u << SMC_BK_BCF0));
    CHECK(c.battery_usable & (1u << SMC_BK_BNCB));
    CHECK(c.battery_usable & (1u << SMC_BK_B0RM));
    CHECK(c.kinfo[SMC_BK_BCF0].verdict == SMC_KV_USABLE && c.kinfo[SMC_BK_BCF0].flags == (R | F));
    CHECK(c.kinfo[SMC_BK_BNCB].type == smc_key_from_str("si8 "));
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(!(v.capabilities & SMC_BATT_CAPACITY_RELATIVE));
    CHECK(v.capacity == 23940u && v.full_charged_capacity == 47880u);
    CHECK(no_writes(&s));
    /* 2: BCF0 present but not readable: not polled, yet its declared size still gives the
     *    B0RM byte order (Asahi takes fw_ge_27 from GET_KEY_INFO size alone) */
    setup(&s, &c);
    sim_battery_keys(&s, 0, 0, 0);
    set_key(&s, "BCF0", NULL, F);
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(!(c.battery_usable & (1u << SMC_BK_BCF0)) && c.bcf0_size == 4);
    CHECK(c.kinfo[SMC_BK_BCF0].verdict == SMC_KV_NOT_READABLE && c.kinfo[SMC_BK_BCF0].size == 4);
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(!(v.capabilities & SMC_BATT_CAPACITY_RELATIVE) && v.capacity == 23940u);
    /* 3: every refusal reason is recorded per key */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    drop_key(&s, "ACPW");
    set_key(&s, "B0AP", "flt ", R);
    set_key(&s, "BUIC", NULL, 0);
    for (x = 0; x < s.nkeys; x++)
        if (s.keys[x].key == smc_key_from_str("B0CT"))
            s.keys[x].size = 4;
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.kinfo[SMC_BK_ACPW].verdict == SMC_KV_ABSENT);
    CHECK(c.kinfo[SMC_BK_B0AP].verdict == SMC_KV_TYPE);
    CHECK(c.kinfo[SMC_BK_BUIC].verdict == SMC_KV_NOT_READABLE);
    CHECK(c.kinfo[SMC_BK_B0CT].verdict == SMC_KV_SIZE && c.kinfo[SMC_BK_B0CT].size == 4);
    CHECK(c.kinfo[SMC_BK_B0AV].verdict == SMC_KV_USABLE);
    /* 4: a signed-declared counter with a negative value is not a reading */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    set_key(&s, "B0RM", "si16", R);
    for (x = 0; x < s.nkeys; x++)
        if (s.keys[x].key == smc_key_from_str("B0RM")) {
            s.keys[x].data[0] = 0x00;
            s.keys[x].data[1] = 0x80;
        }
    CHECK(smc_client_start(&c, 1000000) == SMC_OK);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    CHECK(!SMC_BRAW_HAS(&raw, SMC_BK_B0RM) && SMC_BRAW_HAS(&raw, SMC_BK_B0FC));
}

/* Capacity in real units (MS BATTERY_INFORMATION / BATTERY_STATUS): mWh and mW whenever the
 * nominal voltage (BNCB) and the charge counters are known; relative mode only without them,
 * and then the rate is in capacity units per hour, not unknown. */
static void test_capacity_units(void)
{
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    memset(&raw, 0, sizeof(raw));
    raw.bcf0_size = 1;
#define PUT(k, val) do { raw.v[k] = (val); raw.present |= 1u << (k); } while (0)
    /* the EXP2734 values: B0FC 3551, B0DC 4382 mAh, 3 cells, BUIC 100, full on AC */
    PUT(SMC_BK_B0AV, 12586); PUT(SMC_BK_B0AC, 0); PUT(SMC_BK_B0AP, 0); PUT(SMC_BK_BUIC, 100);
    PUT(SMC_BK_B0FC, 3551); PUT(SMC_BK_B0DC, 4382); PUT(SMC_BK_BNCB, 3);
    PUT(SMC_BK_BSFC, 1); PUT(SMC_BK_CHIS, 1); PUT(SMC_BK_CHNC, 0x400001); PUT(SMC_BK_CH0R, 0);
    /* 1: B0RM unreadable -> still absolute: remaining = BUIC % of full */
    smc_battery_derive(&raw, &v);
    CHECK(!(v.capabilities & SMC_BATT_CAPACITY_RELATIVE));
    CHECK(v.designed_capacity == 49954u);      /* 4382 mAh * 11.4 V; Apple: 49.9 Wh */
    CHECK(v.full_charged_capacity == 40481u);
    CHECK(v.capacity == 40481u && v.rate == 0 && v.state == SMC_CHG_FULL);
    CHECK(v.default_alert1 == 40481u * 4u / 100u && v.granularity == 12u);
    /* discharging at 50 %: capacity from BUIC, mW rate, time from capacity / rate */
    raw.v[SMC_BK_BUIC] = 50; raw.v[SMC_BK_CHIS] = 0; raw.v[SMC_BK_BSFC] = 0;
    raw.v[SMC_BK_CHNC] = 0; raw.v[SMC_BK_B0AP] = -10120; raw.v[SMC_BK_B0AC] = -800;
    smc_battery_derive(&raw, &v);
    CHECK(v.capacity == 20240u && v.rate == -10120 && v.state == SMC_CHG_DISCHARGING);
    CHECK(smc_battery_time_at(&v, -10120) == 7200u);
    /* 2: B0RM readable wins over BUIC */
    PUT(SMC_BK_B0RM, 1700);
    smc_battery_derive(&raw, &v);
    CHECK(v.capacity == 19380u);
    /* 3: no BNCB -> relative; rate in % per hour from the current and the full charge:
     *    -800 mA / 3551 mAh = -22.5 %/h -> -22 (truncated toward zero, never overstated) */
    raw.present &= ~(1u << SMC_BK_BNCB);
    smc_battery_derive(&raw, &v);
    CHECK(v.capabilities & SMC_BATT_CAPACITY_RELATIVE);
    CHECK(v.capacity == 50u && v.full_charged_capacity == 100u);
    CHECK(v.rate == -22);
    CHECK(smc_battery_time_at(&v, v.rate) == 50u * 3600u / 22u);
    /* relative and no current / no full charge -> unknown rate, never a mW value */
    raw.present &= ~(1u << SMC_BK_B0AC);
    smc_battery_derive(&raw, &v);
    CHECK(v.rate == (smc_s32)SMC_BATT_UNKNOWN_RATE);
#undef PUT
}

/* PWR-B0 standing mode. On the standing profile m1n1 itself boots the SMC (pcie_wlan.c
 * smc_init for the Wi-Fi rail; EXP2753 "rtkit(smc): booting"), so the endpoint is live at
 * guest entry; on the GPU pair it is cold (EXP2607/EXP2727) and W0's wake is needed. EXP2414:
 * the RTKit quiesce (SET_AP_PWR/SET_IOP_PWR 0x10) is the identified cause of the EXP2410 SoC
 * reset, so standing mode never sends it. */
static void test_standing_bring_up(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    enum smc_bringup path;
    struct smc_battery_raw raw;
    struct smc_battery_view v;
    /* 1: SMC already running (standing profile): live attach, no RTKit message at all */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) == SMC_OK);
    CHECK(path == SMC_BU_LIVE && smc_client_is_live(&c));
    CHECK(mgmt_messages(&s) == 0 && no_writes(&s));
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    smc_battery_derive(&raw, &v);
    CHECK(!(v.capabilities & SMC_BATT_CAPACITY_RELATIVE) && v.full_charged_capacity == 47880u);
    CHECK(!smc_client_owns_session(&c));
    /* 2: cold SMC (GPU pair): the probe is not answered, then W0's wake, once */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.require_wake = 1;
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) == SMC_OK);
    CHECK(path == SMC_BU_WOKEN && c.rtk.phase == RTK_READY && (c.rtk.flags & RTK_F_WOKEN));
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_INIT) == 1 && no_writes(&s));
    /* 3: kill switch (wake not allowed): today's behaviour, the probe only */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.require_wake = 1;
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) != SMC_OK);
    CHECK(path == SMC_BU_NO_ANSWER && s.nlog == 1 && mgmt_messages(&s) == 0);
    /* 4: wake fails after AP ON (bad shared buffer): no quiesce, inert, one attempt only */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    s.require_wake = 1;
    s.shmem_override = 0x800000000ull;
    c.quiesce_on_fail = 0;
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) != SMC_OK);
    CHECK(path == SMC_BU_WAKE_FAILED);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_AP_PWR, RTK_PWR_QUIESCED) == 0);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_QUIESCED) == 0);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_INIT) == 1);
    /* 5: SMC never answers anything: no answer to the probe, the wake times out, nothing else */
    setup(&s, &c);
    s.mute = 1;
    c.quiesce_on_fail = 0;
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) != SMC_OK);
    CHECK(path == SMC_BU_WAKE_FAILED && sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_INIT) == 1);
    CHECK(sent_mgmt(&s, RTK_MGMT_SET_AP_PWR, RTK_PWR_QUIESCED) == 0);
    /* 6: the default client keeps the reviewed W0 behaviour (quiesce a failed woken session) */
    setup(&s, &c);
    CHECK(c.quiesce_on_fail == 1);
}

/* PWR-B0 architect condition 3: the bench asserts from counters that the default path sent no
 * RTKit management message; the counters must match the wire. */
static void test_send_counters(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    enum smc_bringup path;
    struct smc_battery_raw raw;
    const smc_u64 log_req = ((smc_u64)5 << 52) | 0x03u;
    /* default path on a live SMC: SMC-endpoint reads only */
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_LIVE);
    CHECK(smc_client_probe_battery(&c) == SMC_OK && smc_client_poll_battery(&c, &raw) == SMC_OK);
    CHECK(c.stats.sent_mgmt == 0 && c.stats.sent_system == 0);
    CHECK(c.stats.sent_smc == s.nlog && c.stats.sent_smc > 1);
    /* a syslog request is acked on its own endpoint: counted as system, never management */
    sim_push(&s, RTK_EP_SYSLOG, log_req);
    smc_client_service(&c, 8);
    CHECK(c.stats.sent_system == 1 && c.stats.sent_mgmt == 0);
    /* default path on a cold SMC: the probe only, nothing else */
    setup(&s, &c);
    s.require_wake = 1;
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) != SMC_OK && path == SMC_BU_NO_ANSWER);
    CHECK(c.stats.sent_mgmt == 0 && c.stats.sent_smc == 1 && s.nlog == 1);
    /* the opt-in wake is counted as management */
    setup(&s, &c);
    s.require_wake = 1;
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_WOKEN);
    CHECK(c.stats.sent_mgmt >= 1u && sent_mgmt(&s, RTK_MGMT_SET_IOP_PWR, RTK_PWR_INIT) == 1);
    CHECK(c.stats.sent_mgmt + c.stats.sent_system + c.stats.sent_smc == s.nlog);
}

/* EXP2787 (B0 boot 1, live): Errors 3 with no runtime failure. The live key probe tries BCF0
 * with 1 byte first (older firmware: 4 bytes -> 0x85) and reads AC-i / CHWA, absent on this
 * firmware (0x84). Probe misses are a census, not errors; each key keeps its SMC result. */
static void test_live_probe_misses(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_battery_raw raw;
    enum smc_bringup path;
    smc_u8 b[4];
    setup(&s, &c);
    sim_battery_keys(&s, 0, 1, 1); /* older layout: BCF0 is 4 bytes */
    drop_key(&s, "CHWA");
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_LIVE);
    CHECK(smc_client_probe_battery(&c) == SMC_OK);
    CHECK(c.bcf0_size == 4);
    CHECK(c.stats.errors == 0);
    CHECK(c.stats.probe_misses == 4); /* BCF0/1, AC-i, CHWA, and CHLS (absent in this sim) */
    CHECK(c.kinfo[SMC_BK_CHLS].result == 0x84);
    CHECK(c.kinfo[SMC_BK_ACI].verdict == SMC_KV_LIVE_FAIL && c.kinfo[SMC_BK_ACI].result == 0x84);
    CHECK(c.kinfo[SMC_BK_CHWA].verdict == SMC_KV_LIVE_FAIL && c.kinfo[SMC_BK_CHWA].result == 0x84);
    CHECK(c.kinfo[SMC_BK_BCF0].verdict == SMC_KV_LIVE_OK && c.kinfo[SMC_BK_BCF0].size == 4 &&
          c.kinfo[SMC_BK_BCF0].result == 0x85); /* the 1-byte attempt */
    CHECK(c.kinfo[SMC_BK_CHNC].verdict == SMC_KV_LIVE_FAIL && c.kinfo[SMC_BK_CHNC].result == 0);
    CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK && c.stats.errors == 0);
    /* a runtime failure after the probe is an error, with its code */
    CHECK(smc_client_read(&c, smc_key_from_str("AC-i"), b, 2) != SMC_OK);
    CHECK(c.stats.errors == 1 && c.last_result == 0x84 && c.stats.probe_misses == 4);
}

/* EXP2787: in live mode the ch8* identity keys (BMSN, BMDT; > 4 bytes) cannot be read, and
 * the battery class static data (DesignedCapacity in WMI) and Win32_Battery stayed empty. A
 * unique id must still exist; it is derived from the battery's own design keys. */
static void test_live_unique_id(void)
{
    struct smc_battery_raw raw;
    char id[40];
    memset(&raw, 0, sizeof(raw));
    CHECK(smc_battery_unique_id(&raw, id, sizeof(id)) == 0);
    raw.v[SMC_BK_B0DC] = 4382; raw.present |= 1u << SMC_BK_B0DC;
    CHECK(smc_battery_unique_id(&raw, id, sizeof(id)) == 0); /* needs the cell count too */
    raw.v[SMC_BK_BNCB] = 3; raw.present |= 1u << SMC_BK_BNCB;
    CHECK(smc_battery_unique_id(&raw, id, sizeof(id)) > 0 && strcmp(id, "SMC-3S-4382MAH") == 0);
    CHECK(smc_battery_unique_id(&raw, id, 8) == 0); /* never truncated */
}

/* EXP2788: boot 2 was judged on boot 1's receipts. A receipt carries the boot instant (Unix
 * seconds), computed from the system time and the time since boot. */
static void test_boot_identity(void)
{
    /* 2026-11-19T18:45:00Z = 1795373100 s; 1601->1970 = 11644473600 s */
    const smc_u64 unix_now = 1795373100ull, epoch = 11644473600ull;
    smc_u64 now100 = (unix_now + epoch) * 10000000ull;
    CHECK(smc_boot_time_unix(now100, 600ull * 10000000ull) == unix_now - 600u);
    CHECK(smc_boot_time_unix(now100 + 5000000ull, 600ull * 10000000ull) == unix_now - 600u); /* rounds down */
    CHECK(smc_boot_time_unix(now100, now100 + 1u) == 0u);  /* inconsistent clock: 0, never a guess */
    CHECK(smc_boot_time_unix(10000000ull, 0) == 0u);        /* before 1970 */
}

/* PWR9 / architect: the exact ratio for cross-checks (Windows' own rounding is undocumented). */
static void test_capacity_permille(void)
{
    struct smc_battery_view v;
    memset(&v, 0, sizeof(v));
    v.capacity = 39979; v.full_charged_capacity = 40390;   /* EXP2793 */
    CHECK(smc_battery_permille(&v) == 989u);
    v.capacity = 40390;
    CHECK(smc_battery_permille(&v) == 1000u);
    v.capacity = SMC_BATT_UNKNOWN_CAPACITY;
    CHECK(smc_battery_permille(&v) == 0xffffffffu);
    v.capacity = 1; v.full_charged_capacity = 0;
    CHECK(smc_battery_permille(&v) == 0xffffffffu);
    v.capacity = 50000; v.full_charged_capacity = 40000;  /* never above 1000 */
    CHECK(smc_battery_permille(&v) == 1000u);
}

/* PWR10: typed decode for the key tool (value * 1000, integer only: no FPU in the kernel). */
static void test_key_decode(void)
{
    smc_u8 b[8];
    smc_s64 m = 0;
    smc_u32 bits = 0x42c50000u; /* 98.5f */
    memcpy(b, &bits, 4);
    CHECK(smc_decode_milli(SMC_TYPE_FLT, b, 4, &m) == SMC_OK && m == 98500);
    bits = 0xc0500000u; /* -3.25f */
    memcpy(b, &bits, 4);
    CHECK(smc_decode_milli(SMC_TYPE_FLT, b, 4, &m) == SMC_OK && m == -3250);
    bits = 0x7fc00000u; /* NaN */
    memcpy(b, &bits, 4);
    CHECK(smc_decode_milli(SMC_TYPE_FLT, b, 4, &m) == SMC_E_INVAL);
    CHECK(smc_decode_milli(SMC_TYPE_FLT, b, 2, &m) == SMC_E_SIZE);
    { smc_u64 v = 0x18000ull; memcpy(b, &v, 8); } /* ioft 48.16: 1.5 */
    CHECK(smc_decode_milli(SMC_TYPE_IOFT, b, 8, &m) == SMC_OK && m == 1500);
    b[0] = 0x80; b[1] = 0x62; /* sp78 98.5 = 0x6280, little-endian like every other type here */
    CHECK(smc_decode_milli(SMC_TYPE_SP78, b, 2, &m) == SMC_OK && m == 98500);
    b[0] = 0x80; b[1] = 0xfe; /* sp78 -1.5 */
    CHECK(smc_decode_milli(SMC_TYPE_SP78, b, 2, &m) == SMC_OK && m == -1500);
    b[0] = 0x2c; b[1] = 0x01; /* ui16 300 */
    CHECK(smc_decode_milli(SMC_TYPE_UI16, b, 2, &m) == SMC_OK && m == 300000);
    b[0] = 0xfe; b[1] = 0xff; /* si16 -2 */
    CHECK(smc_decode_milli(SMC_TYPE_SI16, b, 2, &m) == SMC_OK && m == -2000);
    b[0] = 1;
    CHECK(smc_decode_milli(SMC_TYPE_FLAG, b, 1, &m) == SMC_OK && m == 1000);
    memset(b, 0xff, 8); /* ui64 max saturates */
    CHECK(smc_decode_milli(SMC_TYPE_UI64, b, 8, &m) == SMC_OK && m == INT64_MAX);
    CHECK(smc_decode_milli(SMC_TYPE_CH8, b, 4, &m) == SMC_E_INVAL);
    CHECK(smc_decode_milli(SMC_TYPE_HEX, b, 4, &m) == SMC_E_INVAL);
    CHECK(smc_decode_milli(0, b, 4, &m) == SMC_E_INVAL);
}

static void test_key_read_allowlist(void)
{
    static const char *yes[] = { "Tg05", "Tp09", "TB0T", "PSTR", "PHPC", "VD0R", "ID0R",
                                 "B0AT", "#KEY" };
    static const char *no[] = { "MBSE", "NTAP", "CH0B", "CHWA", "F0Ac", "RGEN", "tp09", "#KEZ" };
    smc_u32 i;
    for (i = 0; i < sizeof(yes) / sizeof(yes[0]); i++)
        CHECK(smc_key_read_allowed(smc_key_from_str(yes[i])));
    for (i = 0; i < sizeof(no) / sizeof(no[0]); i++)
        CHECK(!smc_key_read_allowed(smc_key_from_str(no[i])));
}

static void test_key_rate(void)
{
    struct smc_keypath kp;
    smc_u32 i, ok = 0;
    smc_keypath_init(&kp, 1000);
    for (i = 0; i < 30; i++)
        ok += (smc_u32)smc_keypath_take(&kp, 1000, 1);
    CHECK(ok == SMC_KEY_RATE_PER_S);
    CHECK(!smc_keypath_take(&kp, 1000 + 39999, 1));  /* < 1/25 s later: nothing yet */
    CHECK(smc_keypath_take(&kp, 1000 + 40000, 1));   /* one token after 40 ms */
    CHECK(!smc_keypath_take(&kp, 1000 + 40000, 1));
    for (ok = 0, i = 0; i < 60; i++)                 /* refill caps at the burst */
        ok += (smc_u32)smc_keypath_take(&kp, 1000 + 10000000, 1);
    CHECK(ok == SMC_KEY_RATE_PER_S);
    CHECK(smc_keypath_take(&kp, 5, 0));              /* free requests; a clock step back is safe */
}

static struct smc_key_resp key_do(struct smc_keypath *kp, struct smc_client *c, smc_u64 t,
                                  smc_u32 op, smc_u32 index, const char *key, smc_u32 size,
                                  smc_u32 hint)
{
    struct smc_key_req q;
    struct smc_key_resp r;
    memset(&q, 0, sizeof(q));
    q.op = op;
    q.index = index;
    q.key = key ? smc_key_from_str(key) : 0;
    q.size = size;
    q.type_hint = hint;
    smc_keypath_do(kp, c, t, &q, &r);
    return r;
}

static void sensor_keys(struct sim_smc *s)
{
    smc_u32 tg = 0x42c50000u, pw = 0x41200000u; /* 98.5 degC, 10.0 W */
    smc_u32 mbse = 0;
    smc_u64 io = 0x18000ull;
    sim_add_key(s, "Tg05", "flt ", 4, SMC_KEYFLAG_READ, &tg);
    sim_add_key(s, "PSTR", "flt ", 4, SMC_KEYFLAG_READ, &pw);
    sim_add_key(s, "TIOF", "ioft", 8, SMC_KEYFLAG_READ, &io);
    sim_add_key(s, "MBSE", "ui32", 4, SMC_KEYFLAG_READ | SMC_KEYFLAG_WRITE, &mbse);
}

/* Live mode (standing profile): names and <= 4-byte reads; no key info; never a write. */
static void test_key_path_live(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_keypath kp;
    struct smc_key_resp r;
    enum smc_bringup path;
    smc_u32 cmds, i, tg_index = 0;
    char name[5];
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sensor_keys(&s);
    for (i = 0; i < s.nkeys; i++)
        if (s.keys[i].key == smc_key_from_str("Tg05"))
            tg_index = i;
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_LIVE);
    smc_keypath_init(&kp, s.now);
    cmds = c.stats.commands;
    r = key_do(&kp, &c, s.now, SMC_KOP_COUNT, 0, 0, 0, 0);
    CHECK(r.refusal == SMC_KR_OK && r.count == 1280u && c.stats.commands == cmds); /* cached */
    r = key_do(&kp, &c, s.now, SMC_KOP_BY_INDEX, tg_index, 0, 0, 0);
    smc_key_to_str(r.key, name);
    CHECK(r.refusal == SMC_KR_OK && strcmp(name, "Tg05") == 0);
    r = key_do(&kp, &c, s.now, SMC_KOP_BY_INDEX, 1280u, 0, 0, 0);
    CHECK(r.refusal == SMC_KR_RANGE);
    cmds = c.stats.commands;
    r = key_do(&kp, &c, s.now, SMC_KOP_INFO, 0, "Tg05", 0, 0);
    CHECK(r.refusal == SMC_KR_NO_SHMEM && c.stats.commands == cmds); /* nothing sent */
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_FLT);
    CHECK(r.refusal == SMC_KR_OK && r.size == 4 && r.decoded && r.milli == 98500);
    CHECK(r.type == SMC_TYPE_FLT && r.type_source == SMC_TS_HINT);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "PSTR", 4, 0);       /* no hint: raw only */
    CHECK(r.refusal == SMC_KR_OK && !r.decoded && r.type_source == SMC_TS_NONE);
    CHECK(r.data[3] == 0x41 && r.data[2] == 0x20);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 2, 0);       /* wrong size */
    CHECK(r.refusal == SMC_KR_SMC && r.result == 0x85);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tz99", 4, 0);       /* absent */
    CHECK(r.refusal == SMC_KR_SMC && r.result == 0x84);
    cmds = c.stats.commands;
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "MBSE", 4, 0);
    CHECK(r.refusal == SMC_KR_NOT_ALLOWED && c.stats.commands == cmds);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "TIOF", 8, SMC_TYPE_IOFT);
    CHECK(r.refusal == SMC_KR_BAD_SIZE && c.stats.commands == cmds);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 0, 0);
    CHECK(r.refusal == SMC_KR_BAD_SIZE);
    r = key_do(&kp, &c, s.now, 99, 0, 0, 0, 0);
    CHECK(r.refusal == SMC_KR_BAD_OP);
    for (i = 0; i < s.nlog; i++) /* only SMC-endpoint reads, names, never a write */
        CHECK(s.log[i].ep == SMC_ENDPOINT && (smc_msg_cmd(s.log[i].msg) == SMC_MSG_READ_KEY ||
                                             smc_msg_cmd(s.log[i].msg) == SMC_MSG_GET_KEY_BY_INDEX));
    CHECK(no_writes(&s) && c.stats.sent_mgmt == 0);
    CHECK(kp.timeouts == 0 && !kp.disabled && kp.smc_errors == 2 && c.stats.errors == 0);
    /* the rate cap refuses without sending */
    smc_keypath_init(&kp, s.now);
    for (i = 0; i < SMC_KEY_RATE_PER_S; i++)
        CHECK(key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, 0).refusal == SMC_KR_OK);
    cmds = c.stats.commands;
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, 0);
    CHECK(r.refusal == SMC_KR_RATE && c.stats.commands == cmds && kp.refused == 1);
    /* EXP2981: one absent reply whose retry answers is not a failed request: no disable */
    smc_keypath_init(&kp, s.now);
    s.drop_next_reply = 1;
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_FLT);
    CHECK(r.refusal == SMC_KR_OK && r.milli == 98500 && kp.timeouts == 1 && kp.retries_ok == 1);
    CHECK(!kp.disabled && kp.smc_errors == 0 && c.stats.errors == 0);
    /* a read failed by timeout (retry too) disables the key path; the battery session survives
     * (limit is 3 consecutive) */
    smc_keypath_init(&kp, s.now);
    s.mute = 1;
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, 0);
    CHECK(r.refusal == SMC_KR_SMC && kp.timeouts == 2 && kp.disabled);
    s.mute = 0;
    cmds = c.stats.commands;
    r = key_do(&kp, &c, s.now + 10000000, SMC_KOP_READ, 0, "Tg05", 4, 0);
    CHECK(r.refusal == SMC_KR_DISABLED && c.stats.commands == cmds);
    CHECK(c.rtk.phase == RTK_READY);
    {
        struct smc_battery_raw raw;
        CHECK(smc_client_probe_battery(&c) == SMC_OK);
        CHECK(smc_client_poll_battery(&c, &raw) == SMC_OK);
    }
}

/* PWR11 thermal path: a timeout holds the path off for a while instead of disabling it for the
 * whole start, so a sensor's fail-safe never latches on one bad exchange. */
static void test_key_path_holdoff(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_keypath kp;
    struct smc_key_resp r;
    enum smc_bringup path;
    smc_u32 cmds;
    smc_u64 t0;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sensor_keys(&s);
    CHECK(smc_client_bring_up(&c, 0, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_LIVE);
    smc_keypath_init(&kp, s.now);
    smc_keypath_set_holdoff(&kp, 30000000u);
    s.mute = 1;
    t0 = s.now; /* the path's clock: the time passed to it, not the simulator's after the wait */
    r = key_do(&kp, &c, t0, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_FLT);
    CHECK(r.refusal == SMC_KR_SMC && kp.timeouts == 2 && kp.disabled && kp.holdoffs == 1);
    s.mute = 0;
    cmds = c.stats.commands;
    r = key_do(&kp, &c, t0 + 29999999u, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_FLT);
    CHECK(r.refusal == SMC_KR_DISABLED && c.stats.commands == cmds);
    r = key_do(&kp, &c, t0 + 30000000u, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_FLT);
    CHECK(r.refusal == SMC_KR_OK && r.decoded && r.milli == 98500 && !kp.disabled);
    CHECK(kp.resumes == 1 && c.rtk.phase == RTK_READY && no_writes(&s));
    /* holdoff 0 keeps the PWR10 rule: disabled until the next start */
    smc_keypath_init(&kp, s.now);
    s.mute = 1;
    (void)key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, 0);
    s.mute = 0;
    r = key_do(&kp, &c, s.now + 3600000000ull, SMC_KOP_READ, 0, "Tg05", 4, 0);
    CHECK(r.refusal == SMC_KR_DISABLED && kp.holdoffs == 0);
}

/* Shared buffer (woken session, or a future m1n1 hand-over): key info gives the real type. */
static void test_key_path_shmem(void)
{
    static struct sim_smc s;
    static struct smc_client c;
    struct smc_keypath kp;
    struct smc_key_resp r;
    enum smc_bringup path;
    setup(&s, &c);
    sim_battery_keys(&s, 1, 0, 0);
    sensor_keys(&s);
    s.require_wake = 1;
    CHECK(smc_client_bring_up(&c, 1, 500000, 1000000, &path) == SMC_OK && path == SMC_BU_WOKEN);
    smc_keypath_init(&kp, s.now);
    r = key_do(&kp, &c, s.now, SMC_KOP_INFO, 0, "Tg05", 0, 0);
    CHECK(r.refusal == SMC_KR_OK && r.type == SMC_TYPE_FLT && r.size == 4 &&
          r.flags == SMC_KEYFLAG_READ && r.type_source == SMC_TS_KEY_INFO);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "Tg05", 4, SMC_TYPE_UI32); /* info wins */
    CHECK(r.refusal == SMC_KR_OK && r.decoded && r.milli == 98500 &&
          r.type_source == SMC_TS_KEY_INFO);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "TIOF", 8, 0);
    CHECK(r.refusal == SMC_KR_OK && r.size == 8 && r.decoded && r.milli == 1500);
    r = key_do(&kp, &c, s.now, SMC_KOP_READ, 0, "TIOF", 33, 0);
    CHECK(r.refusal == SMC_KR_BAD_SIZE);
    CHECK(no_writes(&s));
}

int main(void)
{
    test_keys();
    test_messages();
    test_write_policy();
    test_reply();
    test_ids();
    test_float();
    test_decode();
    test_battery();
    test_translation();
    test_events();
    test_event_actions();
    test_rtkit_wake();
    test_rtkit_variants();
    test_client_battery(1);
    test_client_battery(0);
    test_client_timeout();
    test_reply_after_preemption();
    test_read_retry();
    test_retry_discriminator();
    test_deadline_after_write();
    test_review_fixes();
    test_live_attach();
    test_ring();
    test_client_irq_mode();
    test_buttons();
    test_stale_reply_discarded();
    test_pending_system_requests_acked();
    test_sweep_fault_not_masked();
    test_woken_session_never_abandoned();
    test_late_probe_reply_not_shmem();
    test_wake_budgets();
    test_w0_key_gate();
    test_capacity_units();
    test_standing_bring_up();
    test_send_counters();
    test_live_probe_misses();
    test_live_unique_id();
    test_boot_identity();
    test_capacity_permille();
    test_key_decode();
    test_key_read_allowlist();
    test_key_rate();
    test_key_path_live();
    test_key_path_holdoff();
    test_key_path_shmem();
    if (failures) {
        fprintf(stderr, "test_smc: %d failure(s)\n", failures);
        return 1;
    }
    printf("test_smc: OK\n");
    return 0;
}
