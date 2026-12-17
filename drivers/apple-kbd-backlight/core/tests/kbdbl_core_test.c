#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kbdbl_core.h"

static int failures;

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
    failures++; } } while (0)

/* A machine table as KCFG would deliver it (values of the first port). */
static struct kbdbl_config sample(void)
{
    struct kbdbl_config c;
    c.contract_version = KBDBL_CONTRACT_VERSION;
    c.pwm_ip = KBDBL_PWM_IP_S5L8920X_FPWM;
    c.channel = 0;
    c.mmio_size = 0x4000u;
    c.clock_hz = 24000000u;
    c.pwm_hz = 25000u;
    c.max_duty_permille = 1000u;
    c.default_level = 90u;
    c.dim_percent = 50u;
    c.idle_timeout_s = 30u;
    c.power_owner = KBDBL_POWER_OWNER_ACPI;
    c.ps_poll_ms = 100u;
    return c;
}

static void test_config(void)
{
    struct kbdbl_config c = sample();
    CHECK(kbdbl_config_validate(&c) == KBDBL_OK);
    CHECK(kbdbl_period_cycles(&c) == 960u);       /* 24 MHz / 25 kHz */
    c.contract_version = KBDBL_CONTRACT_VERSION + 1;
    CHECK(kbdbl_config_validate(&c) == KBDBL_EUNSUPPORTED);
    c = sample(); c.clock_hz = 0;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.pwm_hz = 99;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.pwm_hz = 1000000u;           /* period 24 >= 16 still ok */
    CHECK(kbdbl_config_validate(&c) == KBDBL_OK);
    c = sample(); c.clock_hz = KBDBL_CLOCK_HZ_MIN; c.pwm_hz = 100000u; /* period 10 */
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.max_duty_permille = 0;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.max_duty_permille = 1001;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.default_level = 256;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.dim_percent = 101;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    c = sample(); c.power_owner = 2;
    CHECK(kbdbl_config_validate(&c) == KBDBL_EUNSUPPORTED);
    c = sample(); c.ps_poll_ms = 0;
    CHECK(kbdbl_config_validate(&c) == KBDBL_ERANGE);
    CHECK(kbdbl_config_validate(NULL) == KBDBL_EINVAL);
}

static void test_cycles(void)
{
    struct kbdbl_config c = sample();
    struct kbdbl_cycles y;
    uint32_t level, prev_on = 0;

    CHECK(kbdbl_level_to_cycles(&c, 0, &y) == KBDBL_OK);
    CHECK(y.on == 0 && y.off == 960);
    CHECK(kbdbl_level_to_cycles(&c, 255, &y) == KBDBL_OK);
    CHECK(y.on == 960 && y.off == 0);
    CHECK(kbdbl_level_to_cycles(&c, 1, &y) == KBDBL_OK);
    CHECK(y.on == 4 && y.off == 956);            /* round(960/255) */
    /* macOS host observation: high 248 / low 712 of 960 -> level 66 */
    CHECK(kbdbl_level_to_cycles(&c, 66, &y) == KBDBL_OK);
    CHECK(y.on == 248 && y.off == 712);
    for (level = 0; level <= 255; level++) {
        CHECK(kbdbl_level_to_cycles(&c, level, &y) == KBDBL_OK);
        CHECK(y.on + y.off == 960);
        CHECK(y.on >= prev_on);
        CHECK(level == 0 || y.on > 0);
        prev_on = y.on;
    }
    CHECK(kbdbl_level_to_cycles(&c, 256, &y) == KBDBL_ERANGE);
    c.max_duty_permille = 700;                   /* optional ADT-style cap */
    CHECK(kbdbl_level_to_cycles(&c, 255, &y) == KBDBL_OK);
    CHECK(y.on == 672 && y.off == 288);
    c.max_duty_permille = 1;                     /* tiny cap still lights */
    CHECK(kbdbl_level_to_cycles(&c, 1, &y) == KBDBL_OK);
    CHECK(y.on == 1 && y.off == 959);
    c = sample(); c.clock_hz = 0;
    CHECK(kbdbl_level_to_cycles(&c, 10, &y) == KBDBL_EINVAL);
}

static void test_pmgr(void)
{
    /* EXP2399: boot value 0x244 is a trusted read of a clock-gated block. */
    CHECK(kbdbl_pmgr_ps_raw_valid(0x00000244u));
    CHECK(kbdbl_pmgr_ps_raw_valid(0x000002FFu));
    /* EXP2429: the guest read all-ones; that must never look active. */
    CHECK(!kbdbl_pmgr_ps_raw_valid(0xFFFFFFFFu));
    CHECK(!kbdbl_pmgr_ps_raw_valid(0x800000FFu));        /* RESET */
    CHECK(!kbdbl_pmgr_ps_raw_valid(0x000004FFu));        /* DEV_DISABLE */
    CHECK(!kbdbl_pmgr_ps_raw_valid(0x000010FFu));        /* undocumented bit */
    CHECK(kbdbl_power_ok(0xF, 1, 0x000000FFu));
    CHECK(!kbdbl_power_ok(0xF, 1, 0xFFFFFFFFu));         /* the EXP2429 case */
    CHECK(!kbdbl_power_ok(0xF, 0, 0x000000FFu));         /* no receipt */
    CHECK(!kbdbl_power_ok(0xF, 1, 0x00000244u));         /* nibble disagrees */
    CHECK(!kbdbl_power_ok(KBDBL_PS_INVALID, 1, 0x000000FFu));
    CHECK(!kbdbl_power_ok(0x4, 1, 0x00000244u));
    {
        uint32_t v = 0;
        CHECK(kbdbl_pmgr_ps_target_write(0x00000244u, 0xF, &v) == KBDBL_OK && v == 0x0000024Fu);
        CHECK(kbdbl_pmgr_ps_target_write(0x000002FFu, 0x0, &v) == KBDBL_OK && v == 0x000002F0u);
        v = 0x1234;
        CHECK(kbdbl_pmgr_ps_target_write(0xFFFFFFFFu, 0xF, &v) == KBDBL_EINVAL && v == 0x1234);
        CHECK(kbdbl_pmgr_ps_target_write(0x00000244u, 0x5, &v) == KBDBL_EINVAL);
        CHECK(kbdbl_pmgr_ps_target_write(0x80000244u, 0xF, &v) == KBDBL_EINVAL);
    }
    CHECK(kbdbl_pmgr_ps_request(0x000000F0u, KBDBL_PMGR_PS_PWRGATE) == 0xF0u);
    CHECK(kbdbl_pmgr_ps_request(0x10000300u, KBDBL_PMGR_PS_ACTIVE) == 0x1000030Fu);
    CHECK(kbdbl_pmgr_ps_actual(0x000000F0u) == KBDBL_PMGR_PS_ACTIVE);
    CHECK(kbdbl_pmgr_ps_actual(0x0000030Fu) == KBDBL_PMGR_PS_PWRGATE);
}

static void test_state(void)
{
    struct kbdbl_config c = sample();
    struct kbdbl_state s;

    kbdbl_state_init(&s, &c);
    CHECK(s.user_level == 90);
    CHECK(kbdbl_effective_level(&s, &c) == 0);   /* not in D0 */
    s.in_d0 = 1;
    CHECK(kbdbl_effective_level(&s, &c) == 90);
    s.display = KBDBL_DISPLAY_DIMMED;
    CHECK(kbdbl_effective_level(&s, &c) == 45);
    s.display = KBDBL_DISPLAY_OFF;
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    s.display = KBDBL_DISPLAY_ON;
    s.keyboard_idle = 1;
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    c.idle_timeout_s = 0;                        /* idle-off disabled */
    CHECK(kbdbl_effective_level(&s, &c) == 90);
    c.idle_timeout_s = 30;
    s.keyboard_idle = 0;
    s.user_level_explicit = 1;                   /* user chose 90 */
    s.host_controlled = 1;                       /* Dynamic Lighting owns it */
    s.host_level = 255;                          /* EXP2433: Windows sent 255 */
    CHECK(kbdbl_effective_level(&s, &c) == 90);  /* user level still decides */
    s.host_level = 200;
    CHECK(kbdbl_effective_level(&s, &c) == 71);  /* round(90 * 200 / 255) */
    s.user_level = 0;
    CHECK(kbdbl_effective_level(&s, &c) == 0);   /* user off wins */
    s.user_level = 255;
    CHECK(kbdbl_effective_level(&s, &c) == 200);
    s.keyboard_idle = 1;
    CHECK(kbdbl_effective_level(&s, &c) == 0);   /* idle-off in host mode too */
    s.keyboard_idle = 0;
    /* F2: no user choice -> the Windows slider spans the full range. */
    s.user_level = 90;
    s.user_level_explicit = 0;
    s.host_level = 255;
    CHECK(kbdbl_effective_level(&s, &c) == 255);
    s.host_level = 128;
    CHECK(kbdbl_effective_level(&s, &c) == 128);
    s.host_controlled = 0;                       /* autonomous: default 90 */
    CHECK(kbdbl_effective_level(&s, &c) == 90);
    s.display = KBDBL_DISPLAY_OFF;
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    s.display = KBDBL_DISPLAY_ON;
    s.in_d0 = 0;
    CHECK(kbdbl_effective_level(&s, &c) == 0);
}

static void test_steps(void)
{
    uint32_t level = 0, n = 0;

    while (level < 255 && n < 100) { level = kbdbl_step_level(level, +1); n++; }
    CHECK(level == 255 && n == 16);
    n = 0;
    while (level > 0 && n < 100) { level = kbdbl_step_level(level, -1); n++; }
    CHECK(level == 0 && n == 16);
    CHECK(kbdbl_step_level(255, +1) == 255);
    CHECK(kbdbl_step_level(0, -1) == 0);
    CHECK(kbdbl_step_level(100, +1) == 122);
    CHECK(kbdbl_step_level(100, -1) == 90);
    CHECK(kbdbl_step_level(100, 0) == 100);
    CHECK(kbdbl_step_level(999, -1) == 205);
}

static void test_plan(void)
{
    struct kbdbl_config c = sample();
    struct kbdbl_program p;

    CHECK(kbdbl_plan_transition(&c, 0, 0, &p) == KBDBL_OK);
    CHECK(p.count == 0);
    CHECK(kbdbl_plan_transition(&c, 0, 255, &p) == KBDBL_OK);
    CHECK(p.count == 3 && p.cycles.on == 960 && p.cycles.off == 0);
    CHECK(p.writes[0].offset == 0x1C && p.writes[0].value == 960);
    CHECK(p.writes[1].offset == 0x18 && p.writes[1].value == 0);
    CHECK(p.writes[2].offset == 0x00 && p.writes[2].value == 0x4021u);
    CHECK(kbdbl_plan_transition(&c, 255, 66, &p) == KBDBL_OK);
    CHECK(p.count == 3 && p.writes[0].value == 248 && p.writes[2].value == 0x4021u);
    CHECK(kbdbl_plan_transition(&c, 66, 66, &p) == KBDBL_OK);
    CHECK(p.count == 0);
    CHECK(kbdbl_plan_transition(&c, 66, 0, &p) == KBDBL_OK);
    CHECK(p.count == 1 && p.writes[0].offset == 0 && p.writes[0].value == 0);
    CHECK(kbdbl_plan_transition(&c, 0, 256, &p) == KBDBL_EINVAL);
    c.pwm_ip = 99;
    CHECK(kbdbl_plan_transition(&c, 0, 10, &p) == KBDBL_EUNSUPPORTED);
}

static void test_ip_and_kcfg(void)
{
    struct kbdbl_config c = sample(), out;
    struct kbdbl_geometry g;
    uint32_t w[KBDBL_KCFG_WORDS] = {
        KBDBL_CONTRACT_VERSION, KBDBL_PWM_IP_S5L8920X_FPWM, 0, 0x4000,
        24000000u, 25000u, 700u, 90u, 50u, 0u, 280000u, 1000u, 115000u, 10000u,
        KBDBL_POWER_OWNER_DRIVER, 100u
    };
    const struct kbdbl_pwm_ip *ip = kbdbl_pwm_ip_find(KBDBL_PWM_IP_S5L8920X_FPWM);

    CHECK(ip && ip->mmio_size == 0x4000u && ip->ctrl_run == 0x4021u);
    CHECK(kbdbl_pwm_ip_find(0) == NULL);
    /* Bench read-back: 0x4021 written, 0x4001 read (UPDATE self-clears). */
    CHECK(kbdbl_control_readback_ok(0x4021u, 0x4001u));
    CHECK(kbdbl_control_readback_ok(0x0u, 0x0u));
    CHECK(!kbdbl_control_readback_ok(0x4021u, 0x0u));
    CHECK(!kbdbl_control_readback_ok(0x4021u, 0x4000u));
    c.channel = 1;                                 /* FPWM drives channel 0 only */
    CHECK(kbdbl_config_validate(&c) == KBDBL_EUNSUPPORTED);
    c = sample(); c.mmio_size = 0x8000u;
    CHECK(kbdbl_config_validate(&c) == KBDBL_EUNSUPPORTED);
    c = sample(); c.pwm_ip = 2;
    CHECK(kbdbl_config_validate(&c) == KBDBL_EUNSUPPORTED);

    CHECK(kbdbl_config_from_words(w, KBDBL_KCFG_WORDS, &out, &g) == KBDBL_OK);
    CHECK(out.clock_hz == 24000000u && out.max_duty_permille == 700u);
    CHECK(out.power_owner == KBDBL_POWER_OWNER_DRIVER && out.ps_poll_ms == 100u);
    CHECK(g.width_um == 280000u && g.update_interval_us == 10000u);
    CHECK(kbdbl_config_from_words(w, KBDBL_KCFG_WORDS - 1, &out, &g) == KBDBL_ESHORT);
    w[KBDBL_KCFG_VERSION] = 1;                     /* old contract */
    CHECK(kbdbl_config_from_words(w, KBDBL_KCFG_WORDS, &out, &g) == KBDBL_EUNSUPPORTED);
    w[KBDBL_KCFG_VERSION] = KBDBL_CONTRACT_VERSION;
    w[KBDBL_KCFG_DEPTH_UM] = 0;
    CHECK(kbdbl_config_from_words(w, KBDBL_KCFG_WORDS, &out, &g) == KBDBL_ERANGE);
}

/* Minimal HID short-item parser: sums feature bits per report ID. */
static void hid_feature_bytes(const uint8_t *d, size_t n, unsigned bytes[8],
                              int *collections_balanced)
{
    unsigned bits[8] = {0};
    unsigned size = 0, count = 0, rid = 0, i;
    int depth = 0;
    size_t pos = 0;

    while (pos < n) {
        uint8_t prefix = d[pos];
        unsigned len = prefix & 3u, value = 0, k;
        if (len == 3)
            len = 4;
        for (k = 0; k < len; k++)
            value |= (unsigned)d[pos + 1 + k] << (8 * k);
        switch (prefix & 0xFCu) {
        case 0x84: rid = value; break;              /* Report ID */
        case 0x74: size = value; break;             /* Report Size */
        case 0x94: count = value; break;            /* Report Count */
        case 0xB0: if (rid < 8) bits[rid] += size * count; break; /* Feature */
        case 0xA0: depth++; break;
        case 0xC0: depth--; break;
        default: break;
        }
        pos += 1 + len;
    }
    for (i = 0; i < 8; i++)
        bytes[i] = bits[i] % 8 ? 0xFFFF : bits[i] / 8 + 1; /* + report id byte */
    *collections_balanced = (depth == 0 && pos == n);
}

static void test_descriptor(void)
{
    unsigned bytes[8];
    int balanced = 0;

    hid_feature_bytes(kbdbl_lamparray_descriptor, kbdbl_lamparray_descriptor_len,
                      bytes, &balanced);
    CHECK(balanced);
    CHECK(kbdbl_lamparray_descriptor[0] == 0x05 && kbdbl_lamparray_descriptor[1] == 0x59);
    CHECK(bytes[KBDBL_RID_ATTRIBUTES] == KBDBL_ATTRIBUTES_REPORT_LEN);
    CHECK(bytes[KBDBL_RID_ATTR_REQUEST] == KBDBL_ATTR_REQUEST_REPORT_LEN);
    CHECK(bytes[KBDBL_RID_ATTR_RESPONSE] == KBDBL_ATTR_RESPONSE_REPORT_LEN);
    CHECK(bytes[KBDBL_RID_MULTI_UPDATE] == KBDBL_MULTI_UPDATE_REPORT_LEN);
    CHECK(bytes[KBDBL_RID_RANGE_UPDATE] == KBDBL_RANGE_UPDATE_REPORT_LEN);
    CHECK(bytes[KBDBL_RID_CONTROL] == KBDBL_CONTROL_REPORT_LEN);
}

static void test_reports(void)
{
    struct kbdbl_geometry g = { 280000u, 1000u, 110000u, 10000u };
    struct kbdbl_config c = sample();
    struct kbdbl_state s;
    uint8_t b[64];
    uint16_t id = 0xFFFF;

    CHECK(kbdbl_build_attributes(&g, b, sizeof(b)) == KBDBL_OK);
    CHECK(b[0] == 1 && b[1] == 1 && b[2] == 0);
    CHECK(b[15] == KBDBL_LAMPARRAY_KIND_KEYBOARD);
    CHECK(b[19] == 0x10 && b[20] == 0x27);                /* 10000 us */
    CHECK(kbdbl_build_attributes(&g, b, 22) == KBDBL_ESHORT);
    g.width_um = 0;
    CHECK(kbdbl_build_attributes(&g, b, sizeof(b)) == KBDBL_EINVAL);
    g.width_um = 280000u;

    CHECK(kbdbl_build_lamp_attributes(&g, 0, b, sizeof(b)) == KBDBL_OK);
    CHECK(b[0] == 3 && b[26] == 255);
    CHECK(kbdbl_build_lamp_attributes(&g, 1, b, sizeof(b)) == KBDBL_ERANGE);

    {
        const uint8_t req[] = { 2, 0, 0 };
        CHECK(kbdbl_parse_attr_request(req, sizeof(req), &id) == KBDBL_OK && id == 0);
        CHECK(kbdbl_parse_attr_request(req, 2, &id) == KBDBL_ESHORT);
    }

    CHECK(b[23] == 255 && b[24] == 255 && b[25] == 255); /* graded colour */
    CHECK(b[26] == 255 && b[27] == 1);                   /* programmable */

    kbdbl_state_init(&s, &c);
    s.in_d0 = 1;
    s.user_level_explicit = 1;                   /* these vectors assume user 90 */
    {
        const uint8_t ctl_host[] = { 6, 0 }, ctl_auto[] = { 6, 1 }, bad[] = { 6, 2 };
        const uint8_t multi[] = { 4, 1, 1, 0, 0, 255, 255, 255, 128 };
        const uint8_t multi_rgb_ignored[] = { 4, 1, 0, 0, 0, 255, 0, 0, 40 };
        const uint8_t multi_none[] = { 4, 0, 1, 0, 0, 0, 0, 0, 0 };
        const uint8_t multi_two[] = { 4, 2, 1, 0, 0, 0, 0, 0, 10 };
        const uint8_t multi_bad_id[] = { 4, 1, 1, 1, 0, 0, 0, 0, 255 };
        const uint8_t multi_bad_flag[] = { 4, 1, 2, 0, 0, 0, 0, 0, 255 };
        const uint8_t range[] = { 5, 1, 0, 0, 0, 0, 255, 255, 255, 200 };
        const uint8_t range_bad[] = { 5, 1, 0, 0, 1, 0, 0, 0, 0, 200 };
        const uint8_t range_rev[] = { 5, 1, 1, 0, 0, 0, 0, 0, 0, 200 };

        /* Autonomous (default): updates are accepted but ignored. */
        CHECK(kbdbl_apply_multi_update(&s, multi, sizeof(multi)) == KBDBL_OK);
        CHECK(s.host_level == 0 && kbdbl_effective_level(&s, &c) == 90);
        /* Receipt records the raw tuple even while autonomous. */
        CHECK(s.report_count == 1 && s.last_report_id == 4 && s.last_rgbi[3] == 128);
        CHECK(kbdbl_apply_control(&s, bad, sizeof(bad)) == KBDBL_ERANGE);
        CHECK(!s.host_controlled);
        /* Disable: the lamp keeps the device-set level until updated. */
        CHECK(kbdbl_apply_control(&s, ctl_host, sizeof(ctl_host)) == KBDBL_OK);
        CHECK(s.host_controlled && s.host_level == 255);  /* unity gain */
        CHECK(kbdbl_effective_level(&s, &c) == 90);
        s.host_level = 7;   /* disabling twice is a no-op */
        CHECK(kbdbl_apply_control(&s, ctl_host, sizeof(ctl_host)) == KBDBL_OK);
        CHECK(s.host_level == 7);
        CHECK(kbdbl_apply_multi_update(&s, multi, sizeof(multi)) == KBDBL_OK);
        CHECK(s.host_level == 128 && kbdbl_effective_level(&s, &c) == 45);
        CHECK(kbdbl_apply_multi_update(&s, multi_rgb_ignored, sizeof(multi_rgb_ignored)) == KBDBL_OK);
        CHECK(s.host_level == 40);
        CHECK(kbdbl_apply_multi_update(&s, multi_none, sizeof(multi_none)) == KBDBL_OK);
        CHECK(s.host_level == 40);
        CHECK(kbdbl_apply_multi_update(&s, multi_two, sizeof(multi_two)) == KBDBL_ERANGE);
        CHECK(kbdbl_apply_multi_update(&s, multi_bad_id, sizeof(multi_bad_id)) == KBDBL_ERANGE);
        CHECK(kbdbl_apply_multi_update(&s, multi_bad_flag, sizeof(multi_bad_flag)) == KBDBL_ERANGE);
        CHECK(s.host_level == 40);
        CHECK(kbdbl_apply_multi_update(&s, multi, 8) == KBDBL_ESHORT);
        CHECK(kbdbl_apply_range_update(&s, range, sizeof(range)) == KBDBL_OK);
        CHECK(s.host_level == 200);
        CHECK(kbdbl_apply_range_update(&s, range_bad, sizeof(range_bad)) == KBDBL_ERANGE);
        CHECK(kbdbl_apply_range_update(&s, range_rev, sizeof(range_rev)) == KBDBL_ERANGE);
        CHECK(s.host_level == 200);
        CHECK(kbdbl_apply_control(&s, ctl_auto, sizeof(ctl_auto)) == KBDBL_OK);
        CHECK(kbdbl_effective_level(&s, &c) == 90);
    }
    CHECK(kbdbl_rgbi_to_level(0, 0, 0, 255) == 0);
    CHECK(kbdbl_rgbi_to_level(255, 255, 255, 0) == 0);
    CHECK(kbdbl_rgbi_to_level(255, 255, 255, 255) == 255);
    CHECK(kbdbl_rgbi_to_level(128, 128, 128, 255) == 128);   /* slider via RGB */
    CHECK(kbdbl_rgbi_to_level(255, 255, 255, 64) == 64);     /* slider via I */
    CHECK(kbdbl_rgbi_to_level(10, 200, 30, 255) == 200);     /* colour -> brightest */
}

static void test_exit_receipt(void)
{
    /* Lit lamp, stop written, driver gate confirmed: dark. */
    CHECK(kbdbl_exit_receipt(1, 1, 1, 1, 0, 0) == 0x0Fu);
    CHECK(kbdbl_exit_receipt_dark(0x0Fu));
    /* Lit and no stop written: light left on the wire. */
    CHECK(!kbdbl_exit_receipt_dark(kbdbl_exit_receipt(1, 0, 1, 1, 0, 0)));
    /* Stopped but the driver-owned gate did not read back PWRGATE. */
    CHECK(!kbdbl_exit_receipt_dark(kbdbl_exit_receipt(1, 1, 1, 0, 0, 0)));
    /* Dark already (level 0 in D0), gate confirmed. */
    CHECK(kbdbl_exit_receipt_dark(kbdbl_exit_receipt(0, 0, 1, 1, 0, 0)));
    /* ACPI-owned power: _PS3 gates, the driver only proves the stop. */
    CHECK(kbdbl_exit_receipt_dark(kbdbl_exit_receipt(1, 1, 0, 0, 0, 0)));
    /* Inert and read-only starts never lit the lamp. */
    CHECK(kbdbl_exit_receipt(0, 0, 1, 0, 1, 0) == 0x14u);
    CHECK(kbdbl_exit_receipt_dark(0x14u));
    CHECK(kbdbl_exit_receipt_dark(kbdbl_exit_receipt(0, 0, 1, 0, 0, 1)));
}

/* Persistence: the service key wins; a valid device-key value is migrated
 * once; neither valid -> "never chose" sentinel (F2). */
static void test_user_level_select(void)
{
    const uint32_t none = KBDBL_LEVEL_MAX + 1u;
    int migrate;

    migrate = -1;
    CHECK(kbdbl_user_level_select(1, 120, 1, 60, &migrate) == 120 && migrate == 0);
    migrate = -1;
    CHECK(kbdbl_user_level_select(0, 0, 1, 60, &migrate) == 60 && migrate == 1);
    migrate = -1;
    CHECK(kbdbl_user_level_select(1, 300, 1, 60, &migrate) == 60 && migrate == 1);
    migrate = -1;
    CHECK(kbdbl_user_level_select(0, 0, 0, 0, &migrate) == none && migrate == 0);
    migrate = -1;
    CHECK(kbdbl_user_level_select(1, 256, 1, 256, &migrate) == none && migrate == 0);
    migrate = -1;
    CHECK(kbdbl_user_level_select(1, 0, 1, 200, &migrate) == 0 && migrate == 0); /* 0 is a choice */
    CHECK(kbdbl_user_level_select(1, 255, 0, 0, NULL) == 255);
}

/* Exhaustive properties of the level math over the whole 0..255 domain. */
static void test_level_properties(void)
{
    struct kbdbl_config c = sample();
    struct kbdbl_state s;
    struct kbdbl_cycles cy, prev;
    uint32_t u, h, e, last, period;
    size_t i;

    kbdbl_state_init(&s, &c);
    s.in_d0 = 1;
    s.user_level_explicit = 1;
    s.host_controlled = 1;
    for (u = 0; u <= KBDBL_LEVEL_MAX; u++) {
        last = 0;
        for (h = 0; h <= KBDBL_LEVEL_MAX; h++) {
            s.user_level = u;
            s.host_level = h;
            s.display = KBDBL_DISPLAY_ON;
            e = kbdbl_effective_level(&s, &c);
            CHECK(e <= u && e <= h);                 /* host scales, never boosts */
            CHECK(e >= last);                        /* monotonic in host level */
            if (h == KBDBL_LEVEL_MAX)
                CHECK(e == u);                       /* full host = user level */
            last = e;
            s.display = KBDBL_DISPLAY_DIMMED;
            CHECK(kbdbl_effective_level(&s, &c) <= e);
            s.display = KBDBL_DISPLAY_OFF;
            CHECK(kbdbl_effective_level(&s, &c) == 0);
        }
    }
    /* Symmetric: scaling user by host equals host by user. */
    s.display = KBDBL_DISPLAY_ON;
    s.user_level = 37; s.host_level = 211;
    e = kbdbl_effective_level(&s, &c);
    s.user_level = 211; s.host_level = 37;
    CHECK(kbdbl_effective_level(&s, &c) == e);

    /* Wire mapping: on-cycles monotonic, never above the cap, 0 = no light,
     * any non-zero level emits light; on + off = period. */
    c.max_duty_permille = 700u;
    period = kbdbl_period_cycles(&c);
    CHECK(period == 960u);
    memset(&prev, 0, sizeof(prev));
    for (u = 0; u <= KBDBL_LEVEL_MAX; u++) {
        CHECK(kbdbl_level_to_cycles(&c, u, &cy) == KBDBL_OK);
        CHECK(cy.on + cy.off == period);
        CHECK(cy.on <= (period * 700u + 500u) / 1000u);
        CHECK(u == 0 ? cy.on == 0 : cy.on >= 1);
        if (u)
            CHECK(cy.on >= prev.on);
        prev = cy;
    }
    CHECK(prev.on == 672u);                          /* EXP2494: 255 -> on 672 */
    CHECK(kbdbl_level_to_cycles(&c, 256, &cy) == KBDBL_ERANGE);

    /* Dynamic Lighting colour/intensity: bounded, monotonic in intensity,
     * white at full = 255, accent #0078D4 normalised (0,144,254) @213 -> 212. */
    CHECK(kbdbl_rgbi_to_level(255, 255, 255, 255) == 255);
    CHECK(kbdbl_rgbi_to_level(0, 144, 254, 213) == 212);
    CHECK(kbdbl_rgbi_to_level(0, 0, 0, 255) == 0);
    for (u = 0; u <= KBDBL_LEVEL_MAX; u++) {
        last = 0;
        for (h = 0; h <= KBDBL_LEVEL_MAX; h++) {
            e = kbdbl_rgbi_to_level((uint8_t)u, 0, 0, (uint8_t)h);
            CHECK(e <= u && e >= last);
            last = e;
        }
    }

    /* Hotkey ladder: every value reaches 255 in at most 16 steps up and 0 in
     * at most 16 down; a step always moves unless at the end; step up then
     * down from a ladder value returns to it. */
    for (u = 0; u <= KBDBL_LEVEL_MAX; u++) {
        uint32_t v = u, n = 0;
        while (v < KBDBL_LEVEL_MAX && n < 20) {
            uint32_t next = kbdbl_step_level(v, +1);
            CHECK(next > v);
            v = next; n++;
        }
        CHECK(v == KBDBL_LEVEL_MAX && n <= 16);
        v = u; n = 0;
        while (v > 0 && n < 20) {
            uint32_t next = kbdbl_step_level(v, -1);
            CHECK(next < v);
            v = next; n++;
        }
        CHECK(v == 0 && n <= 16);
    }
    for (i = 0, u = 0; i < 16; i++) {
        uint32_t up = kbdbl_step_level(u, +1);
        CHECK(kbdbl_step_level(up, -1) == u);
        u = up;
    }
}

/* Event sequences through the state the driver keeps (D0, display, idle,
 * Windows takeover, user steps): the lamp is dark exactly when policy says. */
static void test_state_sequences(void)
{
    struct kbdbl_config c = sample();
    struct kbdbl_state s;

    kbdbl_state_init(&s, &c);
    CHECK(kbdbl_effective_level(&s, &c) == 0);             /* before D0 */
    s.in_d0 = 1;                                          /* start: default 90 */
    CHECK(kbdbl_effective_level(&s, &c) == 90);
    s.host_controlled = 1; s.host_level = 213;            /* Windows takes over (accent) */
    CHECK(kbdbl_effective_level(&s, &c) == 213);          /* F2: never chose */
    s.user_level = kbdbl_step_level(s.user_level, +1);    /* Fn+F6: explicit 122 */
    s.user_level_explicit = 1;
    CHECK(s.user_level == 122);
    CHECK(kbdbl_effective_level(&s, &c) == 102);          /* round(122*213/255) */
    s.keyboard_idle = 1;                                  /* idle timer fired */
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    s.keyboard_idle = 0;                                  /* key press */
    CHECK(kbdbl_effective_level(&s, &c) == 102);
    s.display = KBDBL_DISPLAY_DIMMED;
    CHECK(kbdbl_effective_level(&s, &c) == 51);
    s.display = KBDBL_DISPLAY_OFF;                        /* standby / display off */
    s.keyboard_idle = 1;
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    s.display = KBDBL_DISPLAY_ON;                         /* resume, still idle */
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    s.keyboard_idle = 0;
    CHECK(kbdbl_effective_level(&s, &c) == 102);
    s.host_controlled = 0;                                /* autonomous mode */
    CHECK(kbdbl_effective_level(&s, &c) == 122);
    s.in_d0 = 0;                                          /* D0Exit */
    CHECK(kbdbl_effective_level(&s, &c) == 0);
    c.idle_timeout_s = 0;                                 /* contract default: never */
    s.in_d0 = 1; s.keyboard_idle = 1;
    CHECK(kbdbl_effective_level(&s, &c) == 122);
}

/* S0-idle power reference (WdfDeviceStopIdle/ResumeIdle) decided under the
 * lock, called outside it.  Model: two racing callers; the framework count
 * (StopIdle successes - ResumeIdle) must never go negative and must end equal
 * to "light wanted". */
static void test_power_ref(void)
{
    struct kbdbl_power_ref r;
    int count = 0, a, b;

    memset(&r, 0, sizeof(r));
    /* Plain cycle. */
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_ACQUIRE);
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_NONE);   /* in flight */
    CHECK(kbdbl_power_ref_acquired(&r, 1) == 1);                  /* re-decide */
    count++;
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_NONE);
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_RELEASE);
    count--;
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_NONE);
    CHECK(count == 0);

    /* The race: A decides ACQUIRE and is preempted before StopIdle; B now
     * wants no light.  B must not release (that ResumeIdle would precede the
     * StopIdle it balances); A releases after its StopIdle returns. */
    a = kbdbl_power_ref_decide(&r, 1, 0);
    CHECK(a == KBDBL_PREF_ACQUIRE);
    b = kbdbl_power_ref_decide(&r, 0, 0);
    CHECK(b == KBDBL_PREF_NONE);
    count++;                                   /* A's StopIdle succeeds */
    CHECK(kbdbl_power_ref_acquired(&r, 1) == 1);
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_RELEASE);
    count--;
    CHECK(count == 0 && !r.holding && !r.acquiring);

    /* StopIdle failure: no reference held, nothing to release. */
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_ACQUIRE);
    CHECK(kbdbl_power_ref_acquired(&r, 0) == 1);
    CHECK(!r.holding);
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_NONE);

    /* A hardware fault only blocks taking a new reference (as before). */
    CHECK(kbdbl_power_ref_decide(&r, 1, 1) == KBDBL_PREF_NONE);
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_ACQUIRE);
    CHECK(kbdbl_power_ref_acquired(&r, 1) == 1);
    CHECK(kbdbl_power_ref_decide(&r, 1, 1) == KBDBL_PREF_NONE);
    CHECK(kbdbl_power_ref_decide(&r, 0, 1) == KBDBL_PREF_RELEASE);
    CHECK(!r.holding);

    /* Cleanup with nothing in flight releases exactly a held reference. */
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_ACQUIRE);
    CHECK(kbdbl_power_ref_acquired(&r, 1) == 1);
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_RELEASE);
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_NONE);

    /* Removal while an acquire is in flight (review of d34245a9): cleanup's
     * decide sees the acquire and does nothing; the driver then forces
     * wanted = 0 (Removing) so the acquirer releases its own reference on the
     * re-decide; nothing is left held after cleanup. */
    memset(&r, 0, sizeof(r));
    count = 0;
    CHECK(kbdbl_power_ref_decide(&r, 1, 0) == KBDBL_PREF_ACQUIRE);   /* IOCTL thread */
    CHECK(kbdbl_power_ref_decide(&r, 0, 0) == KBDBL_PREF_NONE);      /* cleanup, Removing set */
    count++;                                                       /* StopIdle returns */
    CHECK(kbdbl_power_ref_acquired(&r, 1) == 1);
    CHECK(kbdbl_power_ref_decide(&r, 0 /* Removing forces 0 */, 0) == KBDBL_PREF_RELEASE);
    count--;
    CHECK(count == 0 && !r.holding && !r.acquiring);

    /* Exhaustive two-caller interleavings of decide/call/complete for every
     * pair of wanted values: count stays in 0..1 and converges. */
    for (a = 0; a < 2; a++) {
        for (b = 0; b < 2; b++) {
            int wanted_after = b, act_a, act_b, k;
            memset(&r, 0, sizeof(r));
            count = 0;
            act_a = kbdbl_power_ref_decide(&r, a, 0);
            act_b = kbdbl_power_ref_decide(&r, b, 0);
            /* B's call runs before A's (worst order). */
            if (act_b == KBDBL_PREF_RELEASE) count--;
            CHECK(count >= 0);
            if (act_b == KBDBL_PREF_ACQUIRE) { count++; (void)kbdbl_power_ref_acquired(&r, 1); }
            if (act_a == KBDBL_PREF_ACQUIRE) { count++; (void)kbdbl_power_ref_acquired(&r, 1); }
            if (act_a == KBDBL_PREF_RELEASE) count--;
            CHECK(count >= 0);
            for (k = 0; k < 4; k++) {          /* re-decide loop */
                int act = kbdbl_power_ref_decide(&r, wanted_after, 0);
                if (act == KBDBL_PREF_ACQUIRE) { count++; (void)kbdbl_power_ref_acquired(&r, 1); }
                else if (act == KBDBL_PREF_RELEASE) count--;
                else break;
                CHECK(count >= 0);
            }
            CHECK(count == wanted_after && r.holding == wanted_after);
        }
    }
}

int main(void)
{
    test_config();
    test_cycles();
    test_pmgr();
    test_state();
    test_steps();
    test_plan();
    test_ip_and_kcfg();
    test_descriptor();
    test_reports();
    test_exit_receipt();
    test_user_level_select();
    test_level_properties();
    test_state_sequences();
    test_power_ref();
    if (failures) {
        fprintf(stderr, "kbdbl_core_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("kbdbl_core_test: ok\n");
    return 0;
}
