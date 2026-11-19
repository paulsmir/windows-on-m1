/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_BATTERY_H
#define APPLE_SMC_BATTERY_H
/*
 * SMC battery/AC readings -> Windows battery class units (batclass.h / poclass.h:
 * capacities mWh, rate mW signed, voltage mV, temperature 0.1 K, time s).
 * Key set and status-derivation order follow the observable behaviour of Asahi
 * drivers/power/supply/macsmc-power.c (GPL-2.0-only OR MIT; MIT option,
 * Copyright The Asahi Linux Contributors). Design: PWR1_DESIGN.md section 3.
 * Read-only: nothing here produces an SMC write.
 */
#include "smc_proto.h"

/* Index of every key the battery path reads. Order is the read order. */
enum smc_bkey {
    SMC_BK_B0AV, SMC_BK_B0AC, SMC_BK_B0AP, SMC_BK_BUIC, SMC_BK_B0RM, SMC_BK_B0FC,
    SMC_BK_B0DC, SMC_BK_B0AT, SMC_BK_B0CT, SMC_BK_B0TE, SMC_BK_B0TF, SMC_BK_BNCB,
    SMC_BK_BITV, SMC_BK_BBAD, SMC_BK_BSFC, SMC_BK_BCF0, SMC_BK_CHCE, SMC_BK_CHCC,
    SMC_BK_CHIS, SMC_BK_CHNC, SMC_BK_CH0R, SMC_BK_ACST, SMC_BK_ACI, SMC_BK_ACPW,
    SMC_BK_CHWA, SMC_BK_CHLS, SMC_BK_CHSC,
    SMC_BK_COUNT
};

struct smc_bkey_desc {
    smc_key key;
    smc_u8 size;      /* expected payload size; 0 = variable (BCF0: 1 or 4) */
    smc_u8 is_signed;
};
extern const struct smc_bkey_desc smc_bkey_table[SMC_BK_COUNT];

/* One poll's raw readings. present bit i set <=> key i was read with the right size. */
struct smc_battery_raw {
    smc_u32 present;
    smc_u8 bcf0_size; /* from GET_KEY_INFO at start: 1 => firmware layout >= 27, 4 => older */
    smc_s64 v[SMC_BK_COUNT];
};
#define SMC_BRAW_HAS(r, k) (((r)->present >> (k)) & 1u)

/* Store a raw little-endian payload of `size` bytes into raw->v[k] (checks the table). */
enum smc_status smc_battery_store(struct smc_battery_raw *raw, enum smc_bkey k,
                                  const smc_u8 *payload, smc_u32 size);

enum smc_charge_state {
    SMC_CHG_UNKNOWN = 0,
    SMC_CHG_DISCHARGING,
    SMC_CHG_CHARGING,
    SMC_CHG_NOT_CHARGING, /* on AC, inhibited (limit, BMS, temperature ...) */
    SMC_CHG_FULL
};

/* Mirrors of the batclass values (poclass.h) so the core needs no WDK. */
#define SMC_BATT_POWER_ON_LINE 0x00000001u
#define SMC_BATT_DISCHARGING 0x00000002u
#define SMC_BATT_CHARGING 0x00000004u
#define SMC_BATT_CRITICAL 0x00000008u
#define SMC_BATT_CAPACITY_RELATIVE 0x40000000u
#define SMC_BATT_SYSTEM_BATTERY 0x80000000u
#define SMC_BATT_UNKNOWN_CAPACITY 0xFFFFFFFFu
#define SMC_BATT_UNKNOWN_VOLTAGE 0xFFFFFFFFu
#define SMC_BATT_UNKNOWN_RATE 0x80000000u
#define SMC_BATT_UNKNOWN_TIME 0xFFFFFFFFu
#define SMC_NOMINAL_CELL_MV 3800u /* Asahi MACSMC_NOMINAL_CELL_VOLTAGE_MV (empirical) */

struct smc_battery_view {
    /* BATTERY_INFORMATION */
    smc_u32 capabilities;       /* SYSTEM_BATTERY [| CAPACITY_RELATIVE] */
    smc_u32 designed_capacity;  /* mWh, or 100 when relative */
    smc_u32 full_charged_capacity;
    smc_u32 default_alert1;     /* low/critical: 4 % of full */
    smc_u32 default_alert2;     /* warning/low: 7 % of full (higher than Alert1) */
    smc_u32 cycle_count;
    /* BATTERY_STATUS */
    smc_u32 power_state;
    smc_u32 capacity;           /* mWh, relative %, or UNKNOWN */
    smc_u32 voltage;            /* mV or UNKNOWN */
    smc_s32 rate;               /* mW, <0 discharging, or (s32)UNKNOWN_RATE */
    /* Extra queries */
    smc_u32 temperature_dK;     /* 0.1 K, 0 = unknown */
    smc_u32 estimated_time_s;   /* or UNKNOWN_TIME */
    smc_u8 percent;             /* BUIC, 0xff unknown */
    smc_u8 healthy;             /* !BBAD */
    smc_u8 charge_limit_pct;    /* 0 = none/unknown, else end threshold (read only) */
    enum smc_charge_state state;
    /* BatteryGranularityInformation: smallest capacity step the SMC can report (mWh per
     * 1 mAh of B0RM, rounded up), or 1 (= 1 %) in relative mode. */
    smc_u32 granularity;
};

/* Pure function of the raw snapshot. Never invents a value: anything that cannot be derived
 * from present keys is reported UNKNOWN (or relative when only BUIC is known). */
enum smc_charge_state smc_battery_charge_state(const struct smc_battery_raw *raw, int *on_ac);
void smc_battery_derive(const struct smc_battery_raw *raw, struct smc_battery_view *out);

/* BatteryEstimatedTime. at_rate == 0: the SMC's own estimate (B0TE). at_rate < 0 (mW, a
 * hypothetical discharge rate): remaining capacity / |at_rate|, absolute mode only.
 * Anything else (charging rate, BATTERY_UNKNOWN_RATE, relative mode, unknown capacity)
 * -> SMC_BATT_UNKNOWN_TIME. Never overflows; a result >= UNKNOWN_TIME is clamped below it. */
smc_u32 smc_battery_time_at(const struct smc_battery_view *v, smc_s32 at_rate);

/* EXP2787: identity string when the ch8* keys (BMSN) cannot be read (live mode, no shared
 * buffer): "SMC-<BNCB>S-<B0DC>MAH", from the battery's own design keys. Returns its length, or 0
 * (out untouched beyond a NUL) when BNCB or B0DC is missing or the buffer is too small. A
 * battery of the same design gets the same id; the serial number stays unknown. */
int smc_battery_unique_id(const struct smc_battery_raw *raw, char *out, smc_u32 out_size);

/* Capacity / FullChargedCapacity in 1/1000, truncated, at most 1000; 0xffffffff unknown. */
smc_u32 smc_battery_permille(const struct smc_battery_view *v);

/* Receipt boot identity (EXP2788): the boot instant in Unix seconds from the system time
 * (100 ns since 1601) and the time since boot (100 ns). 0 when inconsistent or before 1970. */
smc_u32 smc_boot_time_unix(smc_u64 now_100ns_1601, smc_u64 since_boot_100ns);

/* Has anything Windows must be told about changed? (BatteryClassStatusNotify trigger) */
int smc_battery_status_changed(const struct smc_battery_view *a, const struct smc_battery_view *b);

/* Manufacture date string BMDT "YYMMDD..." with YY = years since 1992 -> y/m/d. */
int smc_battery_parse_date(const char *s, smc_u32 len, smc_u16 *year, smc_u8 *month, smc_u8 *day);

#endif
