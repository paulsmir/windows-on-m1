/* SPDX-License-Identifier: MIT */
#include "apple_typec_logic.h"
#include "../../shared/include/apple_typec_mailbox.h"

int atc_mailbox_compatible(atc_u32 magic, atc_u32 version)
{
    return magic == ATC_MBOX_MAGIC_VALUE && (version >> 16) == ATC_MBOX_VERSION_MAJOR;
}

atc_urs_event atc_track_port_state(atc_port_tracker *t, atc_u32 port_state)
{
    atc_urs_event ev;

    if (!t)
        return ATC_URS_NOTHING;
    ev = port_state == ATC_PORT_HOST_READY ? ATC_URS_PORT_TYPE_DFP : ATC_URS_DETACH;
    if (t->reported) {
        int was_host = t->last_port_state == ATC_PORT_HOST_READY;
        int is_host = port_state == ATC_PORT_HOST_READY;
        t->last_port_state = port_state;
        if (was_host == is_host)
            return ATC_URS_NOTHING;
        return ev;
    }
    t->reported = 1;
    t->last_port_state = port_state;
    return ev;
}

atc_u32 atc_guest_role_for(int urs_role_host)
{
    return urs_role_host ? 1u : 0u;
}

int atc_resource_goes_to_host(atc_u32 index, int is_interrupt, atc_u32 count)
{
    static const int kind[4] = {0, 1, 0, 1}; /* 0 memory, 1 interrupt */

    if (count != 4 || index >= 4 || kind[index] != (is_interrupt ? 1 : 0))
        return -1;
    return index < 2 ? 1 : 0;
}

int atc_owned_resource_goes_to_host(atc_u32 index, int is_interrupt, atc_u32 count)
{
    if (count < 4 || index >= count || !is_interrupt != !(index == 1 || index == 2))
        return -1;
    return index < 2 ? 1 : 0;
}

int atc_area_covered(const atc_area *areas, atc_u32 count, unsigned long long base,
                     unsigned long long size)
{
    unsigned long long end = base + size;
    atc_u32 i;

    if (size == 0 || end < base)
        return 0;
    while (base < end) {
        unsigned long long next = base;

        for (i = 0; i < count; i++) {
            unsigned long long stop = areas[i].base + areas[i].size;

            if (stop > areas[i].base && areas[i].base <= base && stop > next)
                next = stop;
        }
        if (next == base)
            return 0;
        base = next;
    }
    return 1;
}

atc_mode atc_choose_mode(int table_broken, atc_u32 row_owner, atc_u32 port_owner_switch,
                         atc_u32 dart_owner_switch)
{
    if (table_broken)
        return ATC_MODE_REFUSE;
    if (row_owner <= 1)
        return ATC_MODE_FOLLOW;
    /* Nobody else sets the port up in this boot. */
    return row_owner == 2 && port_owner_switch == 1 && dart_owner_switch == 1 ? ATC_MODE_OWN
                                                                             : ATC_MODE_REFUSE;
}

void atc_decode_partner(atc_u32 pc_status, atc_u32 pc_data, atc_partner *out)
{
    /* spec letter index = (bits 11:10 << 1) | USB3 bit 5 (tipd; tbx_cp_plan_port) */
    static const char pins[8] = {'E', 'F', 'C', 'D', 'A', '?', 'B', '?'};

    if (!out)
        return;
    out->attached = (pc_status & 1u) != 0;
    out->flipped = out->attached && (pc_status & (1u << 4)) != 0;
    out->we_are_host = out->attached && (pc_status & (1u << 6)) && !(pc_data & (1u << 7));
    out->usb2 = out->attached && (pc_data & (1u << 4)) != 0;
    out->usb3 = out->attached && (pc_data & (1u << 5)) != 0;
    out->dp = out->attached && (pc_data & (1u << 8)) != 0;
    out->dp_pin = out->dp ? pins[(((pc_data >> 10) & 3u) << 1) | ((pc_data >> 5) & 1u)] : '?';
    out->hpd = out->dp && (pc_data & (1u << 15)) != 0;
    out->irq_hpd = out->dp && (pc_data & (1u << 14)) != 0;
    out->tbt = out->attached && (pc_data & (1u << 16)) != 0;
}

atc_u32 atc_partner_changes(const atc_partner *prev, const atc_partner *next)
{
    atc_u32 c = 0;

    if (!prev || !next)
        return 0;
    if (!prev->attached && next->attached)
        return ATC_CHANGE_ATTACH | (next->dp ? ATC_CHANGE_DP_ENTER : 0) |
               (next->hpd ? ATC_CHANGE_HPD : 0);
    if (prev->attached && !next->attached)
        return ATC_CHANGE_DETACH | (prev->dp ? ATC_CHANGE_DP_EXIT : 0) |
               (prev->hpd ? ATC_CHANGE_HPD : 0);
    if (!next->attached)
        return 0;
    if (prev->flipped != next->flipped)
        c |= ATC_CHANGE_ORIENTATION;
    if (prev->we_are_host != next->we_are_host)
        c |= ATC_CHANGE_DATA_ROLE;
    if (!prev->dp && next->dp)
        c |= ATC_CHANGE_DP_ENTER;
    if (prev->dp && !next->dp)
        c |= ATC_CHANGE_DP_EXIT;
    if (prev->dp && next->dp && prev->dp_pin != next->dp_pin)
        c |= ATC_CHANGE_DP_PIN;
    if (prev->hpd != next->hpd || next->irq_hpd)
        c |= ATC_CHANGE_HPD;
    if (prev->usb3 != next->usb3 || prev->usb2 != next->usb2)
        c |= ATC_CHANGE_USB_SPEED;
    return c;
}

int atc_isr_claim(atc_u32 event_seq, atc_u32 ack_seq)
{
    return event_seq != ack_seq;
}
