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
