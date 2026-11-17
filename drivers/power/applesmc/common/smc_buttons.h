/* SPDX-License-Identifier: MIT */
#ifndef APPLE_SMC_BUTTONS_H
#define APPLE_SMC_BUTTONS_H
/*
 * Lid and power-button state for the Windows system-button interface (poclass.h
 * GUID_DEVICE_LID / GUID_DEVICE_SYS_BUTTON, IOCTL_GET_SYS_BUTTON_CAPS/EVENT).
 *
 * Sources, both read-only:
 *  - B1 poll: MSLD (u8, lid closed) and bHLD (u32, bit 0 power key down), the keys Asahi
 *    macsmc-input reads at probe; key presence decides the capability (no MSLD = no lid).
 *  - B2 events (only if the user ever approves NTAP=1, W1): 0x7201/0x7203 notifications,
 *    decoded by smc_event_decode. Without NTAP no event arrives and B1 is the only source.
 * The state is the SMC's; this module only turns changes into one pending word per button
 * that the next IOCTL_GET_SYS_BUTTON_EVENT takes. Host-tested; no I/O.
 */
#include "smc_events.h"

#define SMC_KEY_MSLD SMC_KEY4('M', 'S', 'L', 'D')
#define SMC_KEY_BHLD SMC_KEY4('b', 'H', 'L', 'D')

struct smc_buttons {
    smc_u8 lid_present, pwr_present;
    struct smc_lid_tracker lid;
    smc_u32 lid_word;  /* pending IOCTL_GET_SYS_BUTTON_EVENT word, 0 = none */
    smc_u8 pwr_down;   /* last observed key state (edge detection) */
    smc_u8 pwr_known;
    smc_u32 pwr_word;
    smc_u32 lid_changes, pwr_presses, polls;
};

void smc_buttons_init(struct smc_buttons *b, int lid_present, int pwr_present);
/* Caps word for IOCTL_GET_SYS_BUTTON_CAPS on the lid / power interface (0 = not present). */
smc_u32 smc_buttons_caps(const struct smc_buttons *b, int lid);
/* One B1 poll. have_* = the read succeeded with the expected size. `sleeping` = the system is
 * in low-power idle (a press is then a wake, not a power action; Asahi wakeup_mode). */
void smc_buttons_poll(struct smc_buttons *b, int have_msld, smc_u8 msld, int have_bhld,
                      smc_u32 bhld, int sleeping);
/* One decoded SMC event (B2). Events for other kinds are ignored. */
void smc_buttons_event(struct smc_buttons *b, const struct smc_event *ev, int sleeping);
/* Takes and clears the pending word of the lid (lid != 0) or power button; 0 = nothing. */
smc_u32 smc_buttons_take(struct smc_buttons *b, int lid);

#endif
