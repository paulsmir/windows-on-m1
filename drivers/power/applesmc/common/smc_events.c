/* SPDX-License-Identifier: MIT */
#include "smc_events.h"

#define EV_BTN 0x7201u
#define EV_LID 0x7203u
#define BTN_POWER 0x01u
#define BTN_TOUCHID 0x06u
#define BTN_HELD_SHORT 0xfeu
#define BTN_HELD_LONG 0x00u

void smc_event_decode(smc_u32 id, struct smc_event *ev)
{
    smc_u32 type = id >> 16;
    ev->kind = SMC_EV_UNKNOWN;
    ev->pressed = 0;
    ev->lid_closed = 0;
    ev->raw = id;
    if (type == EV_BTN) {
        smc_u8 button = (smc_u8)(id >> 8);
        smc_u8 state = (id & 0xffu) != 0;
        if (button == BTN_POWER || button == BTN_TOUCHID) {
            ev->kind = SMC_EV_POWER_BUTTON;
            ev->pressed = state;
        } else if (button == BTN_HELD_SHORT) {
            ev->kind = SMC_EV_POWER_HELD_SHORT;
        } else if (button == BTN_HELD_LONG) {
            ev->kind = SMC_EV_POWER_HELD_LONG;
            ev->pressed = state;
        }
    } else if (type == EV_LID) {
        ev->kind = SMC_EV_LID;
        ev->lid_closed = ((id >> 8) & 0xffu) != 0;
    } else if ((id & 0xffffff00u) == 0x71010100u || (id & 0xffff0000u) == 0x71060000u ||
               (id & 0xffff0000u) == 0x71130000u) {
        ev->kind = SMC_EV_SUPPLY_CHANGED;
    } else if (id == 0x71020000u) {
        ev->kind = SMC_EV_BATTERY_CRITICAL;
    }
}

smc_u32 smc_lid_initial(struct smc_lid_tracker *t, smc_u8 closed)
{
    t->known = 1;
    t->closed = closed != 0;
    return SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_INITIAL |
           (t->closed ? SMC_SYS_BUTTON_LID_CLOSED : SMC_SYS_BUTTON_LID_OPEN);
}

smc_u32 smc_lid_event(struct smc_lid_tracker *t, smc_u8 closed)
{
    closed = closed != 0;
    if (t->known && t->closed == closed)
        return 0;
    t->known = 1;
    t->closed = closed;
    return SMC_SYS_BUTTON_LID | SMC_SYS_BUTTON_LID_CHANGED |
           (closed ? SMC_SYS_BUTTON_LID_CLOSED : SMC_SYS_BUTTON_LID_OPEN);
}

smc_u32 smc_power_button_event(smc_u8 pressed, int system_sleeping)
{
    if (!pressed)
        return 0;
    return system_sleeping ? SMC_SYS_BUTTON_WAKE : SMC_SYS_BUTTON_POWER;
}

smc_u32 smc_event_actions(const struct smc_event *ev)
{
    switch (ev->kind) {
    case SMC_EV_SUPPLY_CHANGED:
    case SMC_EV_BATTERY_CRITICAL:
        return SMC_ACT_BATTERY_REFRESH;
    case SMC_EV_LID:
        return SMC_ACT_LID;
    case SMC_EV_POWER_BUTTON:
        return ev->pressed ? SMC_ACT_POWER_BUTTON : SMC_ACT_NONE;
    case SMC_EV_POWER_HELD_SHORT:
    case SMC_EV_POWER_HELD_LONG:
    case SMC_EV_UNKNOWN:
    default:
        return SMC_ACT_COUNT_ONLY;
    }
}
