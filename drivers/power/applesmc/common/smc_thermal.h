/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_THERMAL_H
#define APPLE_SMC_THERMAL_H
/*
 * Thermal-zone temperature sensor logic (PWR11), platform independent.
 *
 * One sensor serves one ACPI thermal zone. Each poll tick the driver reads one SMC key (through
 * the read-only key path) and feeds the result here. This module decides what temperature the
 * sensor reports to Windows, in tenths of a kelvin (the IOCTL_THERMAL_READ_TEMPERATURE unit).
 *
 * Every machine-specific value (key, type, size, margin, fail-safe value) comes from the sensor
 * device's ACPI _DSD; nothing here knows a key name.
 *
 * Rules:
 *   - valid reading: a decoded value inside SMC_THERMAL_MIN_MC..SMC_THERMAL_MAX_MC;
 *   - reported = value - margin, converted to tenths of a kelvin, rounded to nearest;
 *   - fail-safe: after failsafe_after consecutive ticks without a valid reading, report
 *     failsafe_dk. It never latches: the next valid reading reports that reading again. Each
 *     entry into fail-safe is counted (receipt);
 *   - before the first valid reading the sensor reports failsafe_dk (startup, not counted as a
 *     fail-safe event);
 *   - crt_dk (0 = off): a reading at or above crt_dk is reported only after crt_debounce
 *     consecutive valid readings at or above it; until then crt_dk - 1 is reported.
 */
#include "smc_proto.h"

#define SMC_THERMAL_MIN_MC (-40000)  /* -40 degC */
#define SMC_THERMAL_MAX_MC 150000    /* 150 degC */
#define SMC_THERMAL_KELVIN_MC 273150 /* 0 degC in milli-kelvin */

struct smc_thermal_cfg {
    smc_s32 margin_mc;       /* subtracted from the reading before conversion */
    smc_u32 failsafe_dk;     /* reported when no valid reading */
    smc_u32 failsafe_after;  /* consecutive invalid ticks before fail-safe (>= 1) */
    smc_u32 crt_dk;          /* 0: no critical debounce */
    smc_u32 crt_debounce;    /* consecutive valid readings >= crt_dk before reporting them */
};

struct smc_thermal_state {
    smc_u32 reported_dk;
    int have_valid;          /* a valid reading since start */
    int failsafe;            /* currently reporting failsafe_dk */
    smc_u32 missed;          /* consecutive ticks without a valid reading */
    smc_u32 crt_count;
    /* receipt counters */
    smc_u32 ticks, valid, invalid;
    smc_u32 failsafe_entries; /* transitions normal -> fail-safe (startup excluded) */
    smc_u32 failsafe_ticks;   /* ticks reported as fail-safe after a valid reading was seen */
    smc_u32 crt_suppressed;
    smc_u32 last_valid_dk;
};

/* Tenths of a kelvin for value_mc - margin_mc, rounded to nearest (half away from zero).
 * Values below 0 K report 0. */
smc_u32 smc_thermal_mc_to_dk(smc_s64 value_mc, smc_s32 margin_mc);
int smc_thermal_valid_mc(smc_s64 value_mc);

/* Fixes a configuration: failsafe_after >= 1; crt_debounce >= 1 when crt_dk != 0. Returns 0 if
 * the configuration is usable, -1 otherwise (failsafe_dk 0, or crt_dk <= failsafe_dk). */
int smc_thermal_cfg_check(struct smc_thermal_cfg *cfg);
void smc_thermal_init(struct smc_thermal_state *st, const struct smc_thermal_cfg *cfg);
/* One poll tick. read_ok: the key read and its decode succeeded; value_mc: the decoded value. */
void smc_thermal_tick(struct smc_thermal_state *st, const struct smc_thermal_cfg *cfg,
                      int read_ok, smc_s64 value_mc);

/* IOCTL_THERMAL_READ_TEMPERATURE completion (as the WDK simsensor sample): complete when the
 * temperature is strictly below low or strictly above high, or the request has expired. */
int smc_thermal_wait_satisfied(smc_u32 temp_dk, smc_u32 low_dk, smc_u32 high_dk);
#define SMC_THERMAL_WAIT_FOREVER 0xffffffffu
/* Expired: timeout_ms == 0, or (timeout != forever and elapsed >= timeout). */
int smc_thermal_wait_expired(smc_u32 timeout_ms, smc_u64 elapsed_ms);

#endif
