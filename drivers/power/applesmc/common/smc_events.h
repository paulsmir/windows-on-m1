/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_EVENTS_H
#define APPLE_SMC_EVENTS_H
/*
 * SMC notification ids (value of a NOTIFICATION message, [63:32]). Ids and meanings follow
 * Asahi drivers/input/misc/macsmc-input.c and drivers/power/supply/macsmc-power.c
 * (GPL-2.0-only OR MIT; MIT option, Copyright The Asahi Linux Contributors). Asahi itself
 * labels the power ids as "predicted"; unknown ids are counted, never acted upon.
 * Notifications only flow after NTAP=1 (an SMC write; not done by the v1 driver).
 */
#include "smc_proto.h"

enum smc_event_kind {
    SMC_EV_UNKNOWN = 0,
    SMC_EV_POWER_BUTTON,     /* pressed/released (power or Touch ID key) */
    SMC_EV_POWER_HELD_SHORT, /* ignored */
    SMC_EV_POWER_HELD_LONG,  /* SMC will force power-off in ~4 s */
    SMC_EV_LID,
    SMC_EV_SUPPLY_CHANGED,   /* charger / port / connector change: re-read battery + AC */
    SMC_EV_BATTERY_CRITICAL
};

struct smc_event {
    enum smc_event_kind kind;
    smc_u8 pressed;    /* POWER_BUTTON / HELD_LONG */
    smc_u8 lid_closed; /* LID */
    smc_u32 raw;
};
void smc_event_decode(smc_u32 id, struct smc_event *ev);

/*
 * What the driver does for one decoded event (PWR4_EVENTS_LID_BUTTON_AC.md section 4).
 * Supply and critical events never carry the new state: they only trigger an immediate
 * battery/AC re-read (ON_LINE / CRITICAL come from CHIS / BCF0, never from the event id).
 * HELD_LONG is the SMC's own forced power-off: Windows cannot stop it, so nothing is
 * started (no shutdown race); HELD_SHORT and unknown ids are counted only.
 */
#define SMC_ACT_NONE 0x0u
#define SMC_ACT_BATTERY_REFRESH 0x1u /* re-read battery + AC now; StatusNotify on change */
#define SMC_ACT_LID 0x2u             /* complete a pending lid IRP (tracker word) */
#define SMC_ACT_POWER_BUTTON 0x4u    /* complete a pending power-button IRP on press */
#define SMC_ACT_COUNT_ONLY 0x8u      /* telemetry counter only */
smc_u32 smc_event_actions(const struct smc_event *ev);

/* Mapping to the Windows system-button interface (poclass.h values mirrored). */
#define SMC_SYS_BUTTON_POWER 0x00000001u
#define SMC_SYS_BUTTON_LID 0x00000004u
#define SMC_SYS_BUTTON_WAKE 0x80000000u
#define SMC_SYS_BUTTON_LID_OPEN 0x00010000u
#define SMC_SYS_BUTTON_LID_CLOSED 0x00020000u
#define SMC_SYS_BUTTON_LID_INITIAL 0x00040000u
#define SMC_SYS_BUTTON_LID_CHANGED 0x00080000u

/*
 * Lid state tracker: returns the IOCTL_GET_SYS_BUTTON_EVENT word for a lid event, or 0 when
 * the event repeats the current state (no change to report).
 */
struct smc_lid_tracker {
    smc_u8 known;
    smc_u8 closed;
};
smc_u32 smc_lid_initial(struct smc_lid_tracker *t, smc_u8 msld_closed);
smc_u32 smc_lid_event(struct smc_lid_tracker *t, smc_u8 closed);
/* Power button: a press is reported once on the rising edge; `system_sleeping` turns it into
 * a wake (SYS_BUTTON_WAKE) and suppresses the power action (Asahi wakeup_mode). */
smc_u32 smc_power_button_event(smc_u8 pressed, int system_sleeping);

#endif
