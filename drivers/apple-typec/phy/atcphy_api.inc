/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * m1n1 entry points of atcphy.c.  The bodies follow the Linux callbacks of
 * Asahi atc.c they replace (named in each comment); included at the end of
 * atcphy.c so they can use its static helpers.
 */

_Static_assert((int)ATCPHY_MODE_OFF == (int)APPLE_ATCPHY_MODE_OFF &&
                   (int)ATCPHY_MODE_USB2 == (int)APPLE_ATCPHY_MODE_USB2 &&
                   (int)ATCPHY_MODE_USB3 == (int)APPLE_ATCPHY_MODE_USB3 &&
                   (int)ATCPHY_MODE_USB3_DP == (int)APPLE_ATCPHY_MODE_USB3_DP &&
                   (int)ATCPHY_MODE_TBT == (int)APPLE_ATCPHY_MODE_TBT &&
                   (int)ATCPHY_MODE_USB4 == (int)APPLE_ATCPHY_MODE_USB4 &&
                   (int)ATCPHY_MODE_DP == (int)APPLE_ATCPHY_MODE_DP,
               "public and internal mode numbering must match");

/* Generation descriptors (atc.c atcphy_hw_t8103 / atcphy_hw_t8122). */
static const struct atcphy_hw atcphy_hw_t8103 = {
    .gen = ATCPHY_GENERATION_T8103,
    .aciophy_lane_mode = ACIOPHY_LANE_MODE_T8103,
    .aciophy_crossbar = ACIOPHY_CROSSBAR_T8103,
};

static const struct atcphy_hw atcphy_hw_t8122 = {
    .gen = ATCPHY_GENERATION_T8122,
    .aciophy_lane_mode = ACIOPHY_LANE_MODE_T8122,
    .aciophy_crossbar = ACIOPHY_CROSSBAR_T8122,
};

/*
 * ADT compatible -> generation.  Only entries confirmed against a real ADT
 * are listed ("atc-phy,t8103": MacBook Air M1 ADT).  The T8122 generation
 * is kept for the next port; its ADT compatible is added once observed.
 */
static const struct {
    const char *compatible;
    const struct atcphy_hw *hw;
} atcphy_hw_table[] = {
    {"atc-phy,t8103", &atcphy_hw_t8103},
};

static const struct atcphy_hw *atcphy_hw_for(const char *compatible)
{
    size_t i;

    if (!compatible)
        return NULL;
    for (i = 0; i < ARRAY_SIZE(atcphy_hw_table); i++) {
        const char *a = atcphy_hw_table[i].compatible;
        const char *b = compatible;
        while (*a && *a == *b) {
            a++;
            b++;
        }
        if (*a == 0 && *b == 0)
            return atcphy_hw_table[i].hw;
    }
    (void)atcphy_hw_t8122;
    return NULL;
}

/* atc.c _atcphy_dwc3_reset_assert(). */
static void _atcphy_dwc3_reset_assert(struct apple_atcphy *atcphy)
{
    lockdep_assert_held(&atcphy->lock);

    atcphy_clear32(atcphy->regs.pipehandler + PIPEHANDLER_AON_GEN, PIPEHANDLER_AON_GEN_DWC3_RESET_N);
    atcphy_set32(atcphy->regs.pipehandler + PIPEHANDLER_AON_GEN,
          PIPEHANDLER_AON_GEN_DWC3_FORCE_CLAMP_EN);
}

bool atcphy_supported(const char *compatible)
{
    return atcphy_hw_for(compatible) != NULL;
}

struct atcphy_owned {
    struct apple_atcphy phy;
    struct apple_tunable t_axi2af, t_common[2], t_usb3[2], t_dp[2], t_usb4[2];
};

atcphy_dev_t *atcphy_create(const char *name, const char *compatible,
                            const struct atcphy_regs *regs,
                            const struct atcphy_tunables *tunables)
{
    const struct atcphy_hw *hw = atcphy_hw_for(compatible);
    struct atcphy_owned *o;
    int i;

    if (!hw || !regs || !tunables || !regs->core || !regs->axi2af || !regs->usb2phy ||
        !regs->pipehandler || !regs->lpdptx)
        return NULL;
    o = atcphy_allocate(sizeof(*o));
    if (!o)
        return NULL;
    o->phy.name = name;
    o->phy.hw = hw;
    o->phy.mode = APPLE_ATCPHY_MODE_OFF;
    o->phy.regs.core = (atcphy_reg_t *)(uintptr_t)regs->core;
    o->phy.regs.axi2af = (atcphy_reg_t *)(uintptr_t)regs->axi2af;
    o->phy.regs.usb2phy = (atcphy_reg_t *)(uintptr_t)regs->usb2phy;
    o->phy.regs.pipehandler = (atcphy_reg_t *)(uintptr_t)regs->pipehandler;
    o->phy.regs.lpdptx = (atcphy_reg_t *)(uintptr_t)regs->lpdptx;

    /* atc.c atcphy_load_tunables(): T8122 has no lane DP tunables. */
    o->t_axi2af.set = tunables->axi2af;
    o->t_common[0].set = tunables->common_a;
    o->t_common[1].set = tunables->common_b;
    o->phy.tunables.axi2af = &o->t_axi2af;
    o->phy.tunables.common[0] = &o->t_common[0];
    o->phy.tunables.common[1] = &o->t_common[1];
    for (i = 0; i < 2; i++) {
        o->t_usb3[i].set = tunables->lane_usb3[i];
        o->t_dp[i].set = tunables->lane_dp[i];
        o->t_usb4[i].set = tunables->lane_usb4[i];
        o->phy.tunables.lane_usb3[i] = &o->t_usb3[i];
        o->phy.tunables.lane_dp[i] = hw->gen == ATCPHY_GENERATION_T8122 ? NULL : &o->t_dp[i];
        o->phy.tunables.lane_usb4[i] = &o->t_usb4[i];
    }
    return &o->phy;
}

void atcphy_destroy(atcphy_dev_t *dev)
{
    atcphy_free(dev); /* struct apple_atcphy is the first member of atcphy_owned */
}

/* atc.c atcphy_probe_finalize(), minus the Linux registrations. */
void atcphy_reset_to_off(atcphy_dev_t *atcphy)
{
    if (!atcphy)
        return;
    _atcphy_dwc3_reset_assert(atcphy);
    atcphy_usb2_power_off(atcphy);
    atcphy_power_off(atcphy);
    atcphy_setup_pipehandler(atcphy);
    atcphy->pipehandler_up = false; /* on the dummy now, also after a loss of power */
}

/* atc.c atcphy_sw_set() + atcphy_mux_set() for an already decided mode. */
int atcphy_set_mode(atcphy_dev_t *atcphy, atcphy_mode_t mode, bool flipped)
{
    if (!atcphy || (int)mode < (int)ATCPHY_MODE_OFF || (int)mode > (int)ATCPHY_MODE_DP)
        return -EINVAL;
    if (atcphy->pipehandler_up)
        return -EBUSY; /* DWC3 still drives the PIPE: dwc3-apple.c contract */
    if (mode != ATCPHY_MODE_OFF)
        atcphy->swap_lanes = flipped;
    if ((int)atcphy->mode == (int)mode)
        return 0;
    return atcphy_configure(atcphy, (enum atcphy_mode)mode);
}

atcphy_mode_t atcphy_get_mode(const atcphy_dev_t *atcphy)
{
    return atcphy ? (atcphy_mode_t)atcphy->mode : ATCPHY_MODE_OFF;
}

/* atc.c atcphy_usb2_set_mode(). */
int atcphy_usb2_set_mode(atcphy_dev_t *atcphy, bool host)
{
    if (!atcphy)
        return -EINVAL;
    if (host)
        atcphy_set32(atcphy->regs.usb2phy + USB2PHY_SIG, USB2PHY_SIG_HOST);
    else
        atcphy_clear32(atcphy->regs.usb2phy + USB2PHY_SIG, USB2PHY_SIG_HOST);
    return 0;
}

/* atc.c atcphy_usb3_set_mode(). */
int atcphy_usb3_set_mode(atcphy_dev_t *atcphy, bool host)
{
    if (!atcphy)
        return -EINVAL;
    if (atcphy->pipehandler_up)
        return 0;
    return atcphy_configure_pipehandler(atcphy, host);
}

/* atc.c atcphy_usb3_power_off(). */
int atcphy_usb3_power_off(atcphy_dev_t *atcphy)
{
    int ret;

    if (!atcphy)
        return -EINVAL;
    ret = atcphy_configure_pipehandler_dummy(atcphy);
    if (ret)
        dev_warn(atcphy->dev, "Failed to switch pipe to dummy: %d", ret);
    atcphy->pipehandler_up = false;
    if (atcphy->mode != APPLE_ATCPHY_MODE_OFF)
        atcphy_configure(atcphy, APPLE_ATCPHY_MODE_OFF);
    return 0;
}

/* atc.c atcphy_dwc3_reset_assert(). */
void atcphy_dwc3_reset_assert(atcphy_dev_t *atcphy)
{
    int ret;

    if (!atcphy)
        return;
    _atcphy_dwc3_reset_assert(atcphy);
    if (atcphy->pipehandler_up) {
        ret = atcphy_configure_pipehandler_dummy(atcphy);
        if (ret)
            dev_warn(atcphy->dev, "Failed to switch PIPE to dummy: %d\n", ret);
        else
            atcphy->pipehandler_up = false;
    }
    atcphy_usb2_power_off(atcphy);
}

/* atc.c atcphy_dwc3_reset_deassert(). */
void atcphy_dwc3_reset_deassert(atcphy_dev_t *atcphy)
{
    if (!atcphy)
        return;
    atcphy_clear32(atcphy->regs.pipehandler + PIPEHANDLER_AON_GEN,
            PIPEHANDLER_AON_GEN_DWC3_FORCE_CLAMP_EN);
    atcphy_set32(atcphy->regs.pipehandler + PIPEHANDLER_AON_GEN, PIPEHANDLER_AON_GEN_DWC3_RESET_N);
}

/* atc.c atcphy_dpphy_validate(). */
u32 atcphy_dp_lanes(const atcphy_dev_t *atcphy)
{
    if (!atcphy)
        return 0;
    switch (atcphy->mode) {
    case APPLE_ATCPHY_MODE_USB3_DP:
        return 2;
    case APPLE_ATCPHY_MODE_DP:
        return 4;
    default:
        return 0;
    }
}

/* atc.c atcphy_dpphy_configure() for set_rate (set_lanes and set_voltages
 * are refused there too: lanes follow the mode, drive is not programmed). */
int atcphy_dp_set_link_rate(atcphy_dev_t *atcphy, u32 mbps)
{
    enum atcphy_dp_link_rate link_rate;

    if (!atcphy)
        return -EINVAL;
    switch (mbps) {
    case 1620:
        link_rate = ATCPHY_DP_LINK_RATE_RBR;
        break;
    case 2700:
        link_rate = ATCPHY_DP_LINK_RATE_HBR;
        break;
    case 5400:
        link_rate = ATCPHY_DP_LINK_RATE_HBR2;
        break;
    case 8100:
        link_rate = ATCPHY_DP_LINK_RATE_HBR3;
        break;
    case 0:
        return 0;
    default:
        dev_err(atcphy->dev, "Unsupported link rate: %u\n", mbps);
        return -EINVAL;
    }
    if (atcphy_dp_lanes(atcphy) == 0)
        return -EINVAL; /* not in a DP mode */
    return atcphy_dp_configure(atcphy, link_rate);
}
