/* SPDX-License-Identifier: MIT */
#include "smc_buttons.h"

void smc_buttons_init(struct smc_buttons *b, int lid_present, int pwr_present)
{
    b->lid_present = lid_present != 0;
    b->pwr_present = pwr_present != 0;
    b->lid.known = 0;
    b->lid.closed = 0;
    b->lid_word = 0;
    b->pwr_down = 0;
    b->pwr_known = 0;
    b->pwr_word = 0;
    b->lid_changes = 0;
    b->pwr_presses = 0;
    b->polls = 0;
}

smc_u32 smc_buttons_caps(const struct smc_buttons *b, int lid)
{
    if (lid)
        return b->lid_present ? SMC_SYS_BUTTON_LID : 0u;
    /* the SMC power key also wakes the system from low-power idle (PWR4 B3) */
    return b->pwr_present ? (SMC_SYS_BUTTON_POWER | SMC_SYS_BUTTON_WAKE) : 0u;
}

static void lid_state(struct smc_buttons *b, smc_u8 closed)
{
    smc_u32 w;
    if (!b->lid_present)
        return;
    if (!b->lid.known) {
        b->lid_word = smc_lid_initial(&b->lid, closed);
        return;
    }
    w = smc_lid_event(&b->lid, closed);
    if (w) {
        /* an unconsumed INITIAL is superseded by the newer state */
        b->lid_word = w;
        b->lid_changes++;
    }
}

static void pwr_state(struct smc_buttons *b, smc_u8 down, int sleeping)
{
    if (!b->pwr_present)
        return;
    down = down != 0;
    /* rising edge only; the first observation sets the baseline (a key held across start
     * is not a press) */
    if (b->pwr_known && down && !b->pwr_down) {
        b->pwr_word |= smc_power_button_event(1, sleeping);
        b->pwr_presses++;
    }
    b->pwr_down = down;
    b->pwr_known = 1;
}

void smc_buttons_poll(struct smc_buttons *b, int have_msld, smc_u8 msld, int have_bhld,
                      smc_u32 bhld, int sleeping)
{
    b->polls++;
    if (have_msld)
        lid_state(b, msld);
    if (have_bhld)
        pwr_state(b, (smc_u8)(bhld & 1u), sleeping);
}

void smc_buttons_event(struct smc_buttons *b, const struct smc_event *ev, int sleeping)
{
    smc_u32 act = smc_event_actions(ev);
    if (act & SMC_ACT_LID)
        lid_state(b, ev->lid_closed);
    else if (ev->kind == SMC_EV_POWER_BUTTON)
        pwr_state(b, ev->pressed, sleeping);
}

smc_u32 smc_buttons_take(struct smc_buttons *b, int lid)
{
    smc_u32 w;
    if (lid) {
        w = b->lid_word;
        b->lid_word = 0;
    } else {
        w = b->pwr_word;
        b->pwr_word = 0;
    }
    return w;
}
