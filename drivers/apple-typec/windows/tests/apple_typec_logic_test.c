#include <assert.h>
#include <stdio.h>

#include "../include/apple_typec_logic.h"
#include "../../shared/include/apple_typec_mailbox.h"

int main(void)
{
    atc_port_tracker t = {0};

    assert(atc_mailbox_compatible(ATC_MBOX_MAGIC_VALUE, 0x00010000));
    assert(atc_mailbox_compatible(ATC_MBOX_MAGIC_VALUE, 0x00010007)); /* minor bump ok */
    assert(!atc_mailbox_compatible(ATC_MBOX_MAGIC_VALUE, 0x00020000)); /* new major: refuse */
    assert(!atc_mailbox_compatible(0, 0x00010000));

    /* First report always goes out (boot state), then only role-relevant changes. */
    assert(atc_track_port_state(&t, ATC_PORT_HOST_READY) == ATC_URS_PORT_TYPE_DFP);
    assert(atc_track_port_state(&t, ATC_PORT_HOST_READY) == ATC_URS_NOTHING);
    assert(atc_track_port_state(&t, ATC_PORT_NONE) == ATC_URS_DETACH);
    assert(atc_track_port_state(&t, ATC_PORT_UNSUPPORTED) == ATC_URS_NOTHING); /* still no host */
    assert(atc_track_port_state(&t, ATC_PORT_FAULT) == ATC_URS_NOTHING);
    assert(atc_track_port_state(&t, ATC_PORT_HOST_READY) == ATC_URS_PORT_TYPE_DFP);
    atc_port_tracker t2 = {0};
    assert(atc_track_port_state(&t2, ATC_PORT_NONE) == ATC_URS_DETACH);
    assert(atc_track_port_state(0, ATC_PORT_NONE) == ATC_URS_NOTHING);

    assert(atc_guest_role_for(1) == 1 && atc_guest_role_for(0) == 0);

    /* Resource contract with the generated ACPI. */
    assert(atc_resource_goes_to_host(0, 0, 4) == 1);
    assert(atc_resource_goes_to_host(1, 1, 4) == 1);
    assert(atc_resource_goes_to_host(2, 0, 4) == 0);
    assert(atc_resource_goes_to_host(3, 1, 4) == 0);
    assert(atc_resource_goes_to_host(0, 1, 4) == -1); /* type mismatch */
    assert(atc_resource_goes_to_host(0, 0, 3) == -1); /* wrong count */
    assert(atc_resource_goes_to_host(4, 0, 4) == -1);
    puts("apple_typec_logic_test: ok");
    return 0;
}
