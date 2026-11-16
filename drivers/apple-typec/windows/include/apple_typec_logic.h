/* SPDX-License-Identifier: MIT */
/*
 * KMDF-independent decisions of the AppleTypeCPort UrsCx client (host-tested).
 */
#ifndef APPLE_TYPEC_LOGIC_H
#define APPLE_TYPEC_LOGIC_H

#ifdef ATC_KERNEL_MODE
#include <ntddk.h>
typedef ULONG atc_u32;
#else
#include <stdbool.h>
#include <stdint.h>
typedef uint32_t atc_u32;
#endif

/* What the driver tells UrsCx (mirrors URS_HARDWARE_EVENT without including it). */
typedef enum {
    ATC_URS_NOTHING = 0,
    ATC_URS_DETACH,           /* UrsReportHardwareEvent(UrsHardwareEventDetach) */
    ATC_URS_PORT_TYPE_DFP,    /* UrsReportHardwareEvent(UrsHardwareEventPortTypeDfp) */
} atc_urs_event;

typedef struct {
    atc_u32 last_port_state;  /* as last reported to UrsCx */
    int reported;             /* nothing reported yet */
} atc_port_tracker;

/* Validates the mailbox identity: magic and the supported major version. */
int atc_mailbox_compatible(atc_u32 magic, atc_u32 version);

/* Maps a mailbox PORT_STATE to the UrsCx event to report (EL2-managed mode). A host-ready
 * port gets PortTypeDfp; anything else Detach; unchanged states report nothing. */
atc_urs_event atc_track_port_state(atc_port_tracker *t, atc_u32 port_state);

/* GUEST_ROLE value for EvtUrsSetRole: 1 for host, 0 for none/function (function is not
 * supported on this platform: the port never becomes a USB device). */
atc_u32 atc_guest_role_for(int urs_role_host);

/* Resource split contract with the generated ACPI (APPL0007 _CRS order):
 * [0] Memory  xHCI register window   -> host child
 * [1] Interrupt xHCI                  -> host child
 * [2] Memory  mailbox window          -> this driver
 * [3] Interrupt mailbox (level)       -> this driver
 * Returns 1 when descriptor `index` of type `is_interrupt` moves to the host role, 0 when
 * it stays, -1 when the list does not match the contract. */
int atc_resource_goes_to_host(atc_u32 index, int is_interrupt, atc_u32 count);

#endif
