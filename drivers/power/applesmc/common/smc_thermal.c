/* SPDX-License-Identifier: MIT */
#include "smc_thermal.h"

smc_u32 smc_thermal_mc_to_dk(smc_s64 value_mc, smc_s32 margin_mc)
{
    smc_s64 mk = value_mc - (smc_s64)margin_mc + SMC_THERMAL_KELVIN_MC; /* milli-kelvin */
    if (mk <= 0)
        return 0;
    if (mk > 429496729500ll)
        return 0xffffffffu;
    return (smc_u32)((mk + 50) / 100);
}

int smc_thermal_valid_mc(smc_s64 value_mc)
{
    return value_mc >= SMC_THERMAL_MIN_MC && value_mc <= SMC_THERMAL_MAX_MC;
}

int smc_thermal_cfg_check(struct smc_thermal_cfg *cfg)
{
    if (cfg->failsafe_after == 0)
        cfg->failsafe_after = 1;
    if (cfg->crt_dk && cfg->crt_debounce == 0)
        cfg->crt_debounce = 1;
    if (cfg->failsafe_dk == 0)
        return -1;
    if (cfg->crt_dk && cfg->crt_dk <= cfg->failsafe_dk)
        return -1;
    return 0;
}

void smc_thermal_init(struct smc_thermal_state *st, const struct smc_thermal_cfg *cfg)
{
    smc_u8 *p = (smc_u8 *)st;
    smc_u32 i;
    for (i = 0; i < sizeof(*st); i++)
        p[i] = 0;
    st->reported_dk = cfg->failsafe_dk;
    st->failsafe = 1; /* startup: nothing read yet */
}

void smc_thermal_tick(struct smc_thermal_state *st, const struct smc_thermal_cfg *cfg,
                      int read_ok, smc_s64 value_mc)
{
    st->ticks++;
    if (read_ok && smc_thermal_valid_mc(value_mc)) {
        smc_u32 dk = smc_thermal_mc_to_dk(value_mc, cfg->margin_mc);
        st->valid++;
        st->have_valid = 1;
        st->missed = 0;
        st->failsafe = 0; /* never latches */
        st->last_valid_dk = dk;
        if (cfg->crt_dk && dk >= cfg->crt_dk) {
            if (++st->crt_count < cfg->crt_debounce) {
                st->crt_suppressed++;
                dk = cfg->crt_dk - 1;
            }
        } else {
            st->crt_count = 0;
        }
        st->reported_dk = dk;
        return;
    }
    st->invalid++;
    st->crt_count = 0;
    if (st->missed < 0xffffffffu)
        st->missed++;
    if (!st->have_valid)
        return; /* still the startup fail-safe value */
    if (!st->failsafe && st->missed >= cfg->failsafe_after) {
        st->failsafe = 1;
        st->failsafe_entries++;
        st->reported_dk = cfg->failsafe_dk;
    }
    if (st->failsafe)
        st->failsafe_ticks++;
}

int smc_thermal_wait_satisfied(smc_u32 temp_dk, smc_u32 low_dk, smc_u32 high_dk)
{
    return temp_dk < low_dk || temp_dk > high_dk;
}

int smc_thermal_wait_expired(smc_u32 timeout_ms, smc_u64 elapsed_ms)
{
    if (timeout_ms == 0)
        return 1;
    if (timeout_ms == SMC_THERMAL_WAIT_FOREVER)
        return 0;
    return elapsed_ms >= timeout_ms;
}
