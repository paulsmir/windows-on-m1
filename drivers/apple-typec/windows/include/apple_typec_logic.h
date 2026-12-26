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

/* The same if Windows owns the port (tools/usb/gen_port_acpi.py):
 * [0] Memory     xHCI register window            -> host child
 * [1] Interrupt  xHCI                            -> host child
 * [2] Interrupt  pin of the port controllers     -> this driver
 * [3...] Memory  the port's other register areas -> this driver */
int atc_owned_resource_goes_to_host(atc_u32 index, int is_interrupt, atc_u32 count);

/* Is [base, base + size) inside the union of the areas?  They may be in any
 * order, touch and overlap. */
typedef struct {
    unsigned long long base;
    unsigned long long size;
} atc_area;
int atc_area_covered(const atc_area *areas, atc_u32 count, unsigned long long base,
                     unsigned long long size);

/* The switches of the service and the owner in the machine table decide what this
 * driver does with a port. */
typedef enum {
    ATC_MODE_REFUSE = 0, /* the device does not start */
    ATC_MODE_FOLLOW,     /* the hypervisor owns the port: mailbox */
    ATC_MODE_OWN,        /* this driver owns it */
} atc_mode;
/* row_owner: 0 = no table, or the port is not in it; 1 = hypervisor; 2 = Windows. */
atc_mode atc_choose_mode(int table_broken, atc_u32 row_owner, atc_u32 port_owner_switch,
                         atc_u32 dart_owner_switch);

/* Port-controller view published raw in PC_STATUS / PC_DATA (tipd register model, CD321x
 * variant; same decoding as the external-display line's tbx_cp_plan_port and Linux tipd):
 * STATUS bit 0 plug present, bit 4 upside down, bit 6 data role (set = we are host/DFP);
 * DATA_STATUS bit 0 data connection, 4 USB2, 5 USB3, 7 USB data role (set = we are the
 * device), 8 DP, 11:10 pin assignment, 14 IRQ_HPD, 15 HPD level, 16 Thunderbolt.
 * Information only for the guest: EL2 decides PHY mode and host role (stage P4). */
typedef struct {
    int attached;
    int flipped;
    int we_are_host;  /* STATUS bit 6 set and DATA_STATUS bit 7 clear */
    int usb2;
    int usb3;
    int dp;
    char dp_pin;      /* 'A'..'F'; '?' when not in DP alt mode or reserved code */
    int hpd;          /* HPD level (DATA_STATUS bit 15) */
    int irq_hpd;      /* IRQ_HPD (bit 14) */
    int tbt;
} atc_partner;

void atc_decode_partner(atc_u32 pc_status, atc_u32 pc_data, atc_partner *out);

/* What changed between two decoded views (bit set). */
#define ATC_CHANGE_ATTACH      (1u << 0)
#define ATC_CHANGE_DETACH      (1u << 1)
#define ATC_CHANGE_ORIENTATION (1u << 2)
#define ATC_CHANGE_DATA_ROLE   (1u << 3)
#define ATC_CHANGE_DP_ENTER    (1u << 4)
#define ATC_CHANGE_DP_EXIT     (1u << 5)
#define ATC_CHANGE_DP_PIN      (1u << 6)
#define ATC_CHANGE_HPD         (1u << 7)
#define ATC_CHANGE_USB_SPEED   (1u << 8)
atc_u32 atc_partner_changes(const atc_partner *prev, const atc_partner *next);

/* ISR decision on the level-triggered mailbox line: claim when EVENT_SEQ != ACK_SEQ. */
int atc_isr_claim(atc_u32 event_seq, atc_u32 ack_seq);

#endif
