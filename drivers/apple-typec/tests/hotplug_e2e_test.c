/* SPDX-License-Identifier: MIT */
/*
 * Hot-plug end to end, offline: m1n1 per-port glue (hv_usb_port: Type-C policy, mailbox,
 * executor queue) + the AppleTypeCPort decisions (apple_typec_logic.c) + a model of
 * UrsCx (host child created on PortTypeDfp, removed on Detach, EvtUrsSetRole after each).
 * Stage P4 contract (DESIGN 4.1/5.4, EL2-managed mode).
 *
 * Safety invariant checked after every step: the guest host child (usbxhci) exists only
 * while EL2 has the xHCI window mapped, except after a forced teardown, which EL2 may do
 * only once the release timeout expired and only with XHCI_HALT before the PHY goes down.
 *
 * Build: cc -DHV_USB_TYPEC_HOST_TEST -DHV_USB_MAILBOX_HOST_TEST -I<m1n1>/src ... (see
 * tests/test_apple_typec.py).
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "hv_usb_port.h"

#include "../windows/include/apple_typec_logic.h"
#include "../shared/include/apple_typec_mailbox.h"

struct sim {
    struct hv_usb_port_svc svc;
    u64 now;
    /* EL2 hardware model */
    bool xhci_mapped;
    bool xhci_running; /* controller not halted */
    enum hv_typec_phy_mode phy;
    bool phy_flipped;
    u32 steps_run;
    u32 halts;
    /* guest model */
    bool guest_alive;  /* port driver answers its interrupt */
    atc_port_tracker tracker;
    atc_partner partner;
    atc_u32 partner_changes; /* OR of changes seen by the DPC */
    bool host_child;
    u32 children_created, children_removed;
    bool forced; /* a forced teardown happened: invariant relaxed until the child is gone */
};

static u32 mrd(struct sim *s, u32 off) { return hv_usb_mbox_read(&s->svc.mbox, off, 2); }
static void mwr(struct sim *s, u32 off, u32 v) { hv_usb_port_on_guest_write(&s->svc, off, 2, v, s->now); }

static void check_invariant(struct sim *s)
{
    if (s->host_child && !s->xhci_mapped)
        assert(s->forced && s->svc.typec.forced_teardowns > 0);
    /* The glue's stage-2 truth follows the executed steps exactly. */
    assert(s->xhci_mapped == hv_usb_port_xhci_mapped(&s->svc));
}

/* UrsCx model: what the class extension does after the client's hardware event. */
static void urscx(struct sim *s, atc_urs_event ev)
{
    if (ev == ATC_URS_PORT_TYPE_DFP && !s->host_child) {
        assert(s->xhci_mapped); /* usbxhci starts on the xHCI window at once */
        s->host_child = true;
        s->children_created++;
        mwr(s, ATC_MBOX_GUEST_ROLE, atc_guest_role_for(1)); /* EvtUrsSetRole(Host) */
    } else if (ev == ATC_URS_DETACH && s->host_child) {
        s->host_child = false;
        s->children_removed++;
        mwr(s, ATC_MBOX_GUEST_ROLE, atc_guest_role_for(0)); /* EvtUrsSetRole(None) */
    }
}

/* AppleTypeCPort ISR + DPC (driver.c) on the level line. */
static void guest_service(struct sim *s)
{
    for (int guard = 0; s->guest_alive && hv_usb_mbox_irq_level(&s->svc.mbox); guard++) {
        u32 seq = mrd(s, ATC_MBOX_EVENT_SEQ);
        atc_partner p;

        assert(guard < 8);
        if (!atc_isr_claim(seq, mrd(s, ATC_MBOX_ACK_SEQ)))
            break;
        mwr(s, ATC_MBOX_ACK_SEQ, seq);
        atc_decode_partner(mrd(s, ATC_MBOX_PC_STATUS), mrd(s, ATC_MBOX_PC_DATA), &p);
        s->partner_changes |= atc_partner_changes(&s->partner, &p);
        s->partner = p;
        urscx(s, atc_track_port_state(&s->tracker, mrd(s, ATC_MBOX_PORT_STATE)));
        check_invariant(s);
    }
}

static void executor(struct sim *s)
{
    enum hv_typec_step st;
    enum hv_typec_phy_mode m;
    bool fl;

    for (;;) {
        bool more = hv_usb_port_next_hw_step(&s->svc, &st, &m, &fl);
        guest_service(s); /* notify steps applied inside next_hw_step */
        check_invariant(s);
        if (!more) {
            /* The guest's answer (GUEST_ROLE 0) may have queued the teardown. */
            if (s->svc.queue.count > s->svc.next)
                continue;
            return;
        }
        switch (st) {
            case HV_TYPEC_STEP_XHCI_UNMAP: s->xhci_mapped = false; break;
            case HV_TYPEC_STEP_XHCI_HALT: s->xhci_running = false; s->halts++; break;
            case HV_TYPEC_STEP_XHCI_MAP: s->xhci_mapped = true; s->xhci_running = true; break;
            case HV_TYPEC_STEP_PHY_ON: s->phy = m; s->phy_flipped = fl; break;
            case HV_TYPEC_STEP_PHY_OFF:
                assert(!s->xhci_running); /* never pull the PHY under a running controller */
                s->phy = HV_TYPEC_PHY_OFF;
                break;
            default: break;
        }
        s->steps_run++;
        hv_usb_port_hw_step_done(&s->svc, true);
        guest_service(s);
        check_invariant(s);
    }
}

static void reading(struct sim *s, const struct hv_tipd_snapshot *snap, u32 events)
{
    hv_usb_port_on_reading(&s->svc, snap, events, s->now);
    executor(s);
    guest_service(s);
}

static void advance(struct sim *s, u64 ms)
{
    u64 end = s->now + ms;
    while (s->now < end) {
        s->now += 10; /* hv_tick granularity is finer; 10 ms is enough for the policy */
        hv_usb_port_on_tick(&s->svc, s->now);
        executor(s);
        guest_service(s);
    }
}

static void sim_init(struct sim *s)
{
    memset(s, 0, sizeof(*s));
    hv_usb_port_init(&s->svc, true, HV_USB_MBOX_CAP_USB3 | HV_USB_MBOX_CAP_DP_ALT);
    s->guest_alive = true;
}

/* D0Entry of the port driver: one read of the boot state. */
static void guest_d0(struct sim *s)
{
    assert(atc_mailbox_compatible(mrd(s, ATC_MBOX_MAGIC), mrd(s, ATC_MBOX_VERSION)));
    atc_decode_partner(mrd(s, ATC_MBOX_PC_STATUS), mrd(s, ATC_MBOX_PC_DATA), &s->partner);
    urscx(s, atc_track_port_state(&s->tracker, mrd(s, ATC_MBOX_PORT_STATE)));
    guest_service(s);
}

static const struct hv_tipd_snapshot NOTHING = {0};
static const struct hv_tipd_snapshot HUB = { /* USB2 hub, we host, normal orientation */
    .status = HV_TIPD_STATUS_PLUG_PRESENT | (1u << 6),
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
};
static const struct hv_tipd_snapshot HUB_FLIPPED = {
    .status = HV_TIPD_STATUS_PLUG_PRESENT | HV_TIPD_STATUS_PLUG_UPSIDE_DOWN | (1u << 6),
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2,
};
static const struct hv_tipd_snapshot DOCK = { /* EXP2477: pin D dock, flipped, HPD high */
    .status = 0x108282ff, .data_status = 0x00008571, .power_status = 0x000d,
};
static const struct hv_tipd_snapshot DP_ONLY = { /* DP sink adapter, pin C, no USB */
    .status = HV_TIPD_STATUS_PLUG_PRESENT | (1u << 6), .data_status = 0x00008501,
};
static const struct hv_tipd_snapshot HOST_PARTNER = { /* the partner is a USB host */
    .status = HV_TIPD_STATUS_PLUG_PRESENT,
    .data_status = HV_TIPD_DATA_CONNECTION | HV_TIPD_DATA_USB2 | HV_TIPD_DATA_USB_DATA_ROLE,
};

static void boot_with_dock_then_unplug_and_hub(void)
{
    struct sim s;
    sim_init(&s);
    /* Cold plug: m1n1 (TBX) set USB3+DP before the handoff and reported it (reason 4). */
    assert(hv_usb_port_adopt_boot(&s.svc, &DOCK, HV_TYPEC_PHY_USB3_DP, true));
    s.xhci_mapped = s.xhci_running = true;
    s.phy = HV_TYPEC_PHY_USB3_DP;
    assert(((mrd(&s, ATC_MBOX_PHY_PLAN) & ATC_PLAN_REASON_MASK) >> ATC_PLAN_REASON_SHIFT) ==
           ATC_PLAN_REASON_BOOT);
    guest_d0(&s);
    assert(s.host_child && s.children_created == 1);
    assert(s.partner.dp && s.partner.dp_pin == 'D' && s.partner.hpd && s.partner.flipped);
    /* Same reading again (observer first poll): nothing changes. */
    reading(&s, &DOCK, 0);
    advance(&s, 1000);
    assert(s.steps_run == 0 && s.phy == HV_TYPEC_PHY_USB3_DP);

    /* Unplug: guest lets go first, then EL2 unmaps, halts, takes the PHY down. */
    reading(&s, &NOTHING, HV_TIPD_INT_PLUG_EVENT);
    assert(!s.host_child && s.children_removed == 1);
    assert(s.partner_changes & ATC_CHANGE_DETACH && s.partner_changes & ATC_CHANGE_DP_EXIT);
    assert(!s.xhci_mapped && s.phy == HV_TYPEC_PHY_OFF && s.halts == 1);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.svc.typec.state == HV_TYPEC_OFF && s.svc.typec.forced_teardowns == 0);

    /* Hot plug of a USB2 hub: after the debounce a USB2 host, then the guest child. */
    s.partner_changes = 0;
    reading(&s, &HUB, HV_TIPD_INT_PLUG_EVENT);
    assert(!s.host_child && !s.xhci_mapped); /* nothing before the debounce */
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.xhci_mapped && s.host_child && s.children_created == 2);
    assert(s.phy == HV_TYPEC_PHY_USB2 && !s.phy_flipped);
    assert(s.partner_changes & ATC_CHANGE_ATTACH);
    assert(mrd(&s, ATC_MBOX_PORT_STATE) == ATC_PORT_HOST_READY);
    puts("  boot dock -> unplug -> hub: ok");
}

static void replug_flipped_with_latched_event(void)
{
    struct sim s;
    sim_init(&s);
    guest_d0(&s); /* driver loaded with nothing attached */
    assert(!s.host_child);
    reading(&s, &HUB, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.host_child && !s.phy_flipped);
    /* Fast unplug + replug the other way round between two polls: STATUS differs only in
     * orientation, INT_EVENT latched the plug: full cycle, PHY re-set flipped. */
    reading(&s, &HUB_FLIPPED, HV_TIPD_INT_PLUG_EVENT);
    assert(!s.host_child && s.children_removed == 1);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.host_child && s.children_created == 2 && s.phy_flipped);
    assert(s.partner.flipped && (s.partner_changes & ATC_CHANGE_ORIENTATION));
    /* Same orientation, same data, latched plug event again: still a full cycle. */
    reading(&s, &HUB_FLIPPED, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.host_child && s.children_created == 3 && s.children_removed == 2);
    puts("  flipped replug, latched plug event: ok");
}

static void unsupported_partners_never_get_a_host_child(void)
{
    struct sim s;
    sim_init(&s);
    guest_d0(&s);
    reading(&s, &DP_ONLY, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(!s.host_child && !s.xhci_mapped && s.steps_run == 0);
    assert(mrd(&s, ATC_MBOX_PORT_STATE) == ATC_PORT_UNSUPPORTED);
    assert(s.partner.dp && s.partner.dp_pin == 'C' && s.partner.hpd);
    reading(&s, &NOTHING, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    reading(&s, &HOST_PARTNER, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(!s.host_child && !s.xhci_mapped && !s.partner.we_are_host);
    assert(mrd(&s, ATC_MBOX_PORT_STATE) == ATC_PORT_UNSUPPORTED);
    puts("  DP-only sink and host partner: no host child: ok");
}

static void hung_guest_forced_teardown(void)
{
    struct sim s;
    sim_init(&s);
    guest_d0(&s);
    reading(&s, &HUB, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.host_child);
    s.guest_alive = false; /* the port driver stops answering */
    reading(&s, &NOTHING, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_GUEST_RELEASE_TIMEOUT_MS - 20);
    assert(s.xhci_mapped && s.xhci_running && s.phy == HV_TYPEC_PHY_USB2); /* still waits */
    s.forced = true; /* from here the invariant allows a stale child */
    advance(&s, 40);
    assert(s.svc.typec.forced_teardowns == 1 && !s.xhci_mapped && s.halts == 1);
    assert(s.phy == HV_TYPEC_PHY_OFF);
    /* The guest recovers: it sees PORT_STATE none and removes its child late. */
    s.guest_alive = true;
    guest_service(&s);
    assert(!s.host_child);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.svc.typec.state == HV_TYPEC_OFF);
    puts("  hung guest: forced teardown only after the timeout, halt before PHY off: ok");
}

static void dp_alt_entry_on_running_host_keeps_usb(void)
{
    /* EL2-managed P4: no alt-mode policy yet.  A dock that enters DP alt mode after it
     * was attached (EXP2484: 0x71 then 0x8571) does not cycle the USB host; the guest
     * learns DP entry + HPD from the published DATA_STATUS. */
    struct hv_tipd_snapshot early = DOCK;
    struct sim s;
    sim_init(&s);
    guest_d0(&s);
    early.data_status = 0x71;
    reading(&s, &early, HV_TIPD_INT_PLUG_EVENT);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.host_child && s.phy == HV_TYPEC_PHY_USB2 && s.phy_flipped);
    u32 created = s.children_created, run = s.steps_run;
    s.partner_changes = 0;
    reading(&s, &DOCK, 1u << 10 /* data status changed */);
    advance(&s, HV_TYPEC_DEBOUNCE_MS + 20);
    assert(s.children_created == created && s.steps_run == run && s.host_child);
    assert(s.partner_changes == (ATC_CHANGE_DP_ENTER | ATC_CHANGE_HPD));
    assert(s.partner.dp_pin == 'D');
    puts("  DP entry under a running host: no USB cycle, guest sees DP+HPD: ok");
}

int main(void)
{
    boot_with_dock_then_unplug_and_hub();
    replug_flipped_with_latched_event();
    unsupported_partners_never_get_a_host_child();
    hung_guest_forced_teardown();
    dp_alt_entry_on_running_host_keeps_usb();
    puts("hotplug_e2e_test: ok");
    return 0;
}
