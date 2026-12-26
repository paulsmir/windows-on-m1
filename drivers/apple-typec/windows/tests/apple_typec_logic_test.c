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
    /* Partner decoding: hardware readings of the dock (EXP2477 0x8571, EXP2396 0x8573)
     * and the external-display line's pin table (tbx_cp_plan_port "EFCDA?B?"). */
    atc_partner a, b, none;
    atc_decode_partner(0, 0, &none);
    assert(!none.attached && none.dp_pin == '?');
    atc_decode_partner(0x108282ffu, 0x8571u, &a);
    assert(a.attached && a.flipped && a.we_are_host && a.usb2 && a.usb3 && a.dp);
    assert(a.dp_pin == 'D' && a.hpd && !a.irq_hpd && !a.tbt);
    atc_decode_partner(0x108282efu, 0x8573u, &b); /* same dock, other orientation */
    assert(!b.flipped && b.dp_pin == 'D');
    assert(atc_partner_changes(&a, &b) == ATC_CHANGE_ORIENTATION);
    {
        static const struct { atc_u32 data; char pin; } pin_cases[] = {
            {0x0101u, 'E'}, {0x0121u, 'F'}, {0x0501u, 'C'}, {0x0521u, 'D'},
            {0x0901u, 'A'}, {0x0d01u, 'B'}, {0x0921u, '?'}, {0x0d21u, '?'},
        };
        for (unsigned i = 0; i < sizeof(pin_cases) / sizeof(pin_cases[0]); i++) {
            atc_partner p;
            atc_decode_partner(0x41u, pin_cases[i].data, &p);
            assert(p.dp && p.dp_pin == pin_cases[i].pin);
        }
    }
    /* EXP2484: dock first reported 0x71 (no DP yet), then 0x8571: DP entry + HPD. */
    atc_decode_partner(0x108282ffu, 0x71u, &b);
    assert(b.attached && !b.dp && b.dp_pin == '?');
    assert(atc_partner_changes(&b, &a) == (ATC_CHANGE_DP_ENTER | ATC_CHANGE_HPD));
    assert(atc_partner_changes(&a, &b) == (ATC_CHANGE_DP_EXIT | ATC_CHANGE_HPD));
    assert(atc_partner_changes(&none, &a) == (ATC_CHANGE_ATTACH | ATC_CHANGE_DP_ENTER | ATC_CHANGE_HPD));
    assert(atc_partner_changes(&a, &none) == (ATC_CHANGE_DETACH | ATC_CHANGE_DP_EXIT | ATC_CHANGE_HPD));
    assert(atc_partner_changes(&none, &none) == 0);
    /* IRQ_HPD with an unchanged level is still an HPD event. */
    atc_decode_partner(0x108282ffu, 0x8571u | (1u << 14), &b);
    assert(b.irq_hpd && atc_partner_changes(&a, &b) == ATC_CHANGE_HPD);
    /* The proxy cable: partner is the host, we are the device (DATA_STATUS bit 7). */
    atc_decode_partner(0x41u, 0x91u, &b);
    assert(b.attached && !b.we_are_host);
    atc_decode_partner(0x01u, 0x11u, &b); /* STATUS bit 6 clear: UFP */
    assert(!b.we_are_host);
    /* Pin change inside DP (C -> D) and USB3 appearing. */
    atc_decode_partner(0x41u, 0x0501u, &a);
    atc_decode_partner(0x41u, 0x0521u, &b);
    assert(atc_partner_changes(&a, &b) == (ATC_CHANGE_DP_PIN | ATC_CHANGE_USB_SPEED));
    atc_decode_partner(0x41u, 0x0011u, &a);
    atc_decode_partner(0x41u, 0x0031u, &b);
    assert(atc_partner_changes(&a, &b) == ATC_CHANGE_USB_SPEED);
    atc_decode_partner(0x01u, 0x0031u, &a);
    assert(atc_partner_changes(&a, &b) == ATC_CHANGE_DATA_ROLE);

    /* ISR claim on the level line, including sequence wrap. */
    assert(!atc_isr_claim(5, 5) && atc_isr_claim(6, 5) && atc_isr_claim(0, 0xffffffffu));
    /* Port owned by Windows: memory, interrupt, interrupt, memory... */
    assert(atc_owned_resource_goes_to_host(0, 0, 9) == 1 && atc_owned_resource_goes_to_host(1, 1, 9) == 1);
    assert(atc_owned_resource_goes_to_host(2, 1, 9) == 0 && atc_owned_resource_goes_to_host(3, 0, 9) == 0);
    assert(atc_owned_resource_goes_to_host(8, 0, 9) == 0 && atc_owned_resource_goes_to_host(9, 0, 9) == -1);
    assert(atc_owned_resource_goes_to_host(0, 1, 9) == -1 && atc_owned_resource_goes_to_host(2, 0, 9) == -1);
    assert(atc_owned_resource_goes_to_host(3, 1, 9) == -1 && atc_owned_resource_goes_to_host(0, 0, 3) == -1);
    /* The mailbox layout is not taken for it. */
    assert(atc_owned_resource_goes_to_host(2, 0, 4) == -1);

    {
        const atc_area areas[] = {{0x5000, 0x1000}, {0x1000, 0xc00}, {0x1c00, 0x400},
                                  {0x1800, 0x1000}, {~0ull, 0x10}};
        assert(atc_area_covered(areas, 5, 0x1000, 0x1800));
        assert(atc_area_covered(areas, 5, 0x5fff, 1));
        assert(!atc_area_covered(areas, 5, 0x1000, 0x1801));
        assert(!atc_area_covered(areas, 5, 0xfff, 2) && !atc_area_covered(areas, 5, 0x3000, 0x2001));
        assert(!atc_area_covered(areas, 5, 0x1000, 0) && !atc_area_covered(areas, 5, 0x1000, ~0ull));
        assert(!atc_area_covered(areas, 0, 0x1000, 1));
    }

    /* Never two owners, never none. */
    for (unsigned port = 0; port < 3; port++)
        for (unsigned dart = 0; dart < 3; dart++) {
            for (unsigned owner = 0; owner < 4; owner++)
                assert(atc_choose_mode(1, owner, port, dart) == ATC_MODE_REFUSE);
            assert(atc_choose_mode(0, 0, port, dart) == ATC_MODE_FOLLOW);
            assert(atc_choose_mode(0, 1, port, dart) == ATC_MODE_FOLLOW);
            assert(atc_choose_mode(0, 2, port, dart) ==
                   (port == 1 && dart == 1 ? ATC_MODE_OWN : ATC_MODE_REFUSE));
            assert(atc_choose_mode(0, 3, port, dart) == ATC_MODE_REFUSE);
        }
    puts("apple_typec_logic_test: ok");
    return 0;
}
