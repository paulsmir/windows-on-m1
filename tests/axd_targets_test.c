/* SPDX-License-Identifier: MIT */
/* Host test of the KMD display-target table (axd_targets.c). */
#include <stdio.h>
#include <stdlib.h>

#include "axd_coldplug.h"
#include "axd_dptx.h"
#include "axd_extconn.h"
#include "axd_targets.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);                                \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

static const struct axd_mode panel = {2560, 1600, 60000};

/* EXP2477 list, first entries the cold plug saw (refresh in mHz from 16.16) */
static const struct axd_mode ext_modes[] = {
    {1920, 1080, 60000}, {1920, 1080, 59940}, {2560, 1080, 59978}, {3440, 1440, 59973},
    {3440, 1440, 49987}, {1920, 1200, 59950},
};
#define N_EXT ((uint32_t)(sizeof(ext_modes) / sizeof(ext_modes[0])))

static void test_default_is_today(void)
{
    struct axd_targets s;
    struct axd_child c;
    struct axd_targets_config off = {false, 2, true};

    /* switch off: one source, one child, only 0 -> 0, whatever the broker says */
    axd_targets_init(&s, &off, &panel);
    CHECK(s.count == 1);
    CHECK(axd_targets_child(&s, 0, &c));
    CHECK(c.child_uid == 0 && c.acpi_uid == 0 && c.output == AXD_OUTPUT_INTERNAL &&
          c.hpd == AXD_HPD_INTERRUPTIBLE);
    CHECK(!axd_targets_child(&s, 1, &c));
    CHECK(axd_targets_source_ok(&s, 0) && !axd_targets_source_ok(&s, 1));
    CHECK(axd_targets_target_ok(&s, 0) && !axd_targets_target_ok(&s, 1));
    CHECK(axd_targets_path_ok(&s, 0, 0) && !axd_targets_path_ok(&s, 0, 1));
    CHECK(axd_targets_mode_ok(&s, 0, &panel));
    struct axd_mode other = {1920, 1200, 60000};
    CHECK(!axd_targets_mode_ok(&s, 0, &other));
    CHECK(axd_targets_post_target(&s, 0) == 0 && axd_targets_post_target(&s, AXD_TARGET_ANY) == 0);
    CHECK(axd_targets_vsync_target(&s, 0) == 0);

    /* switch on but the broker has one instance (old m1n1): still today */
    struct axd_targets_config one = {true, 1, false};
    axd_targets_init(&s, &one, &panel);
    CHECK(s.count == 1);
}

static void test_two_targets(void)
{
    struct axd_targets s;
    struct axd_child c;
    struct axd_targets_config on = {true, 2, false};
    struct axd_mode m;

    axd_targets_init(&s, &on, &panel);
    CHECK(s.count == 2);
    CHECK(axd_targets_child(&s, 1, &c));
    CHECK(c.child_uid == 1 && c.output == AXD_OUTPUT_DISPLAYPORT_EXTERNAL && c.instance == 1 &&
          c.hpd == AXD_HPD_INTERRUPTIBLE);
    /* not connected yet: no path to target 1 */
    CHECK(!axd_targets_path_ok(&s, 1, 1));
    CHECK(!axd_targets_preferred(&s, 1, &m));

    /* cold-plug connector block: connected, list seq 1 -> notify */
    CHECK(axd_targets_connector(&s, 1, true, 1, ext_modes, N_EXT));
    /* the same block again: no notification */
    CHECK(!axd_targets_connector(&s, 1, true, 1, ext_modes, N_EXT));
    CHECK(axd_targets_path_ok(&s, 1, 1));
    CHECK(!axd_targets_path_ok(&s, 0, 1)); /* no clone without the flag */
    CHECK(!axd_targets_path_ok(&s, 1, 0));
    CHECK(axd_targets_preferred(&s, 1, &m));
    CHECK(m.width == 3440 && m.height == 1440 && m.refresh_mhz == 59973);

    /* commit both identity paths; present masks are per source */
    CHECK(axd_targets_commit(&s, 0, 0, &panel));
    CHECK(axd_targets_commit(&s, 1, 1, &m));
    CHECK(axd_targets_present_mask(&s, 0) == 1u && axd_targets_present_mask(&s, 1) == 2u);
    CHECK(axd_targets_vsync_target(&s, 1) == 1 && axd_targets_vsync_target(&s, 7) == 0);
    /* a mode not in the list is refused and changes nothing */
    struct axd_mode bad = {3840, 2160, 60000};
    CHECK(!axd_targets_commit(&s, 1, 1, &bad));
    CHECK(s.t[1].mode.width == 3440);
    /* the panel never takes an external mode */
    CHECK(!axd_targets_commit(&s, 0, 0, &m));

    /* release: always the panel, whatever id Windows passes */
    CHECK(axd_targets_post_target(&s, 1) == 0);

    /* unplug: notify, committed state dropped, no path, present mask empty */
    CHECK(axd_targets_connector(&s, 1, false, 0, NULL, 0));
    CHECK(!s.t[1].committed && !axd_targets_path_ok(&s, 1, 1));
    CHECK(axd_targets_present_mask(&s, 1) == 0u);
    /* replug a different monitor (new list, seq 2): notify, must recommit */
    struct axd_mode fhd[1] = {{1920, 1080, 60000}};
    CHECK(axd_targets_connector(&s, 1, true, 2, fhd, 1));
    CHECK(!s.t[1].committed);
    CHECK(axd_targets_preferred(&s, 1, &m) && m.width == 1920);
    /* same sink, list re-read with a new sequence but identical content: still notify */
    CHECK(axd_targets_connector(&s, 1, true, 3, fhd, 1));
    /* the panel is never changed through a connector block */
    CHECK(!axd_targets_connector(&s, 0, false, 0, NULL, 0));
    CHECK(s.t[0].connected);
}

static void test_clone(void)
{
    struct axd_targets s;
    struct axd_targets_config on = {true, 2, true};
    struct axd_mode m;

    axd_targets_init(&s, &on, &panel);
    CHECK(axd_targets_connector(&s, 1, true, 1, ext_modes, N_EXT));
    CHECK(axd_targets_path_ok(&s, 0, 1));
    CHECK(!axd_targets_path_ok(&s, 1, 0));
    CHECK(axd_targets_preferred(&s, 1, &m));
    CHECK(axd_targets_commit(&s, 0, 0, &panel) && axd_targets_commit(&s, 0, 1, &m));
    /* Duplicate: one present goes to both pipes */
    CHECK(axd_targets_present_mask(&s, 0) == 3u && axd_targets_present_mask(&s, 1) == 0u);
}

static void test_preferred_ties_and_caps(void)
{
    struct axd_targets s;
    struct axd_targets_config on = {true, 9, false};
    struct axd_mode m;
    struct axd_mode tie[3] = {{1920, 1080, 59940}, {1920, 1080, 60060}, {1920, 1080, 60000}};
    struct axd_mode many[AXD_TARGETS_MAX_MODES + 4];
    uint32_t i;

    axd_targets_init(&s, &on, &panel);
    CHECK(s.count == AXD_TARGETS_MAX); /* capped */
    CHECK(axd_targets_connector(&s, 2, true, 1, tie, 3));
    CHECK(axd_targets_preferred(&s, 2, &m) && m.refresh_mhz == 60000);
    /* equal distance to 60 Hz: the earlier entry */
    struct axd_mode tie2[2] = {{1920, 1080, 59940}, {1920, 1080, 60060}};
    CHECK(axd_targets_connector(&s, 2, true, 2, tie2, 2));
    CHECK(axd_targets_preferred(&s, 2, &m) && m.refresh_mhz == 59940);
    /* more modes than the table holds: the list is truncated, not overrun */
    for (i = 0; i < AXD_TARGETS_MAX_MODES + 4; i++)
        many[i] = (struct axd_mode){640 + i, 480, 60000};
    CHECK(axd_targets_connector(&s, 3, true, 1, many, AXD_TARGETS_MAX_MODES + 4));
    CHECK(s.t[3].mode_count == AXD_TARGETS_MAX_MODES);
    CHECK(axd_targets_preferred(&s, 3, &m) && m.width == 640 + AXD_TARGETS_MAX_MODES - 1);
    CHECK(!axd_targets_target_ok(&s, AXD_TARGETS_MAX));
}

static uint32_t reg(const AXD_EXTCONN *c, uint32_t off)
{
    uint32_t v = 0;
    CHECK(AxdExtConnRead(c, off, &v));
    return v;
}

/* S1p-a: the connector block from the EXP2477-shaped cold-plug record, then
 * the KMD table reading it as target 1 */
static void test_coldplug_connector(void)
{
    AXD_EXTCONN c;
    AXD_COLDPLUG_VIEW v = {AXD_COLDPLUG_STAGE_DONE, 1, 'D', 2, 5400, 32, 3440, 1440, 0x3bf8fd, 32};

    CHECK(AxdColdplugRefreshMilliHz(0x3bf8fd) == 59973);
    CHECK(AxdColdplugRefreshMilliHz(60u << 16) == 60000);
    CHECK(AxdColdplugRateCode(5400) == AXD_DP_LINK_HBR2 && AxdColdplugRateCode(1234) == 0);

    CHECK(AxdExtConnInit(&c, 1, 2, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));
    CHECK(AxdExtConnFromColdplug(&c, &v));
    CHECK(reg(&c, AXD_EXTCONN_REG_STATE) == AxdConnConnected);
    CHECK(reg(&c, AXD_EXTCONN_REG_LINK) == (1u | ('D' << 8) | (2u << 16) | (AXD_DP_LINK_HBR2 << 24)));
    CHECK(reg(&c, AXD_EXTCONN_REG_MODE_COUNT) == 1);
    CHECK(reg(&c, AXD_EXTCONN_REG_ACTIVE_MODE) == 0);
    CHECK(reg(&c, AXD_EXTCONN_REG_EDID_LENGTH) == 0);
    /* an external instance is hot-pluggable by type, even though S1p-a raises no event */
    CHECK(reg(&c, AXD_EXTCONN_REG_FLAGS) == AXD_EXTCONN_FLAG_HOTPLUG);
    CHECK(c.Modes[0].Width == 3440 && c.Modes[0].Height == 1440 &&
          c.Modes[0].RefreshMilliHz == 59973 && c.Modes[0].Bpc == 8 && c.Modes[0].DcpId == 32 &&
          (c.Modes[0].Flags & AXD_EXTCONN_MODE_FLAG_PREFERRED));

    /* the KMD table built from that block */
    struct axd_targets s;
    struct axd_targets_config on = {true, 2, false};
    struct axd_mode m = {c.Modes[0].Width, c.Modes[0].Height, c.Modes[0].RefreshMilliHz}, pref;
    axd_targets_init(&s, &on, &panel);
    CHECK(axd_targets_connector(&s, 1, reg(&c, AXD_EXTCONN_REG_STATE) == AxdConnConnected,
                                reg(&c, AXD_EXTCONN_REG_MODE_LIST_SEQ), &m, 1));
    CHECK(axd_targets_preferred(&s, 1, &pref) && pref.refresh_mhz == 59973);
    CHECK(axd_targets_commit(&s, 1, 1, &pref));

    /* records that did not reach DONE, or with an unknown rate, leave the block alone */
    AXD_EXTCONN d;
    CHECK(AxdExtConnInit(&d, 1, 2, AXD_EXTCONN_CONNECTOR_DISPLAYPORT));
    AXD_COLDPLUG_VIEW skip = v;
    skip.Stage = 2; /* PLAN: EXP2484 */
    CHECK(!AxdExtConnFromColdplug(&d, &skip));
    CHECK(reg(&d, AXD_EXTCONN_REG_STATE) == AxdConnDisconnected);
    AXD_COLDPLUG_VIEW odd = v;
    odd.RateMbps = 3240;
    CHECK(!AxdExtConnFromColdplug(&d, &odd));
    odd = v;
    odd.TimingIndex = -1;
    CHECK(!AxdExtConnFromColdplug(&d, &odd));
    CHECK(reg(&d, AXD_EXTCONN_REG_STATE) == AxdConnDisconnected);
}

int main(void)
{
    test_default_is_today();
    test_two_targets();
    test_clone();
    test_preferred_ties_and_caps();
    test_coldplug_connector();
    printf("axd_targets_test: OK\n");
    return 0;
}
