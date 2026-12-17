/*
 * Apple keyboard backlight portable core.  No OS, hardware or machine data.
 * Sources for every constant: docs/drivers/kbd-backlight/DESIGN.md.
 */
#include "kbdbl_core.h"

/* ---- PWM IP table ------------------------------------------------------- */

static const struct kbdbl_pwm_ip kbdbl_pwm_ips[] = {
    {
        KBDBL_PWM_IP_S5L8920X_FPWM, KBDBL_FPWM_MMIO_SIZE, 1u,
        KBDBL_FPWM_REG_CONTROL, KBDBL_FPWM_REG_ON_CYCLES, KBDBL_FPWM_REG_OFF_CYCLES,
        KBDBL_FPWM_CTRL_RUN, KBDBL_FPWM_CTRL_STOP
    },
};

const struct kbdbl_pwm_ip *kbdbl_pwm_ip_find(uint32_t kind)
{
    size_t i;

    for (i = 0; i < sizeof(kbdbl_pwm_ips) / sizeof(kbdbl_pwm_ips[0]); i++)
        if (kbdbl_pwm_ips[i].kind == kind)
            return &kbdbl_pwm_ips[i];
    return NULL;
}

int kbdbl_control_readback_ok(uint32_t programmed, uint32_t live)
{
    return live == (programmed & ~KBDBL_FPWM_CTRL_UPDATE);
}

uint32_t kbdbl_exit_receipt(int was_lit, int stop_written, int driver_power,
                            int gated, int fault, int read_only)
{
    return (was_lit ? KBDBL_EXIT_WAS_LIT : 0u) |
           (stop_written ? KBDBL_EXIT_STOP_WRITTEN : 0u) |
           (driver_power ? KBDBL_EXIT_DRIVER_POWER : 0u) |
           (gated ? KBDBL_EXIT_GATED : 0u) |
           (fault ? KBDBL_EXIT_FAULT : 0u) |
           (read_only ? KBDBL_EXIT_READ_ONLY : 0u);
}

int kbdbl_exit_receipt_dark(uint32_t r)
{
    if ((r & KBDBL_EXIT_WAS_LIT) && !(r & KBDBL_EXIT_STOP_WRITTEN))
        return 0;
    /* A faulted or read-only start never lit the lamp and writes no PS. */
    if (r & (KBDBL_EXIT_FAULT | KBDBL_EXIT_READ_ONLY))
        return !(r & KBDBL_EXIT_WAS_LIT);
    if ((r & KBDBL_EXIT_DRIVER_POWER) && !(r & KBDBL_EXIT_GATED))
        return 0;
    return 1;
}

/* ---- configuration and register values -------------------------------- */

int kbdbl_config_validate(const struct kbdbl_config *c)
{
    uint32_t period;

    if (!c)
        return KBDBL_EINVAL;
    const struct kbdbl_pwm_ip *ip;

    if (c->contract_version != KBDBL_CONTRACT_VERSION)
        return KBDBL_EUNSUPPORTED;
    ip = kbdbl_pwm_ip_find(c->pwm_ip);
    if (!ip || c->channel >= ip->channels || c->mmio_size != ip->mmio_size)
        return KBDBL_EUNSUPPORTED;
    if (c->clock_hz < KBDBL_CLOCK_HZ_MIN || c->clock_hz > KBDBL_CLOCK_HZ_MAX)
        return KBDBL_ERANGE;
    if (c->pwm_hz < KBDBL_PWM_HZ_MIN || c->pwm_hz > KBDBL_PWM_HZ_MAX)
        return KBDBL_ERANGE;
    if (c->max_duty_permille == 0 || c->max_duty_permille > 1000)
        return KBDBL_ERANGE;
    if (c->default_level > KBDBL_LEVEL_MAX || c->dim_percent > 100)
        return KBDBL_ERANGE;
    if (c->idle_timeout_s > 3600)
        return KBDBL_ERANGE;
    if (c->power_owner > KBDBL_POWER_OWNER_DRIVER)
        return KBDBL_EUNSUPPORTED;
    if (c->ps_poll_ms == 0 || c->ps_poll_ms > 1000)
        return KBDBL_ERANGE;
    period = kbdbl_period_cycles(c);
    if (period < KBDBL_PERIOD_MIN)
        return KBDBL_ERANGE;
    return KBDBL_OK;
}

uint32_t kbdbl_period_cycles(const struct kbdbl_config *c)
{
    if (!c || c->pwm_hz == 0)
        return 0;
    /* Same rounding as AppleARMPWMDevice::startPWMWithFrequency. */
    return (uint32_t)(((uint64_t)c->clock_hz + c->pwm_hz / 2u) / c->pwm_hz);
}

int kbdbl_level_to_cycles(const struct kbdbl_config *c, uint32_t level,
                          struct kbdbl_cycles *out)
{
    uint64_t period, on, scaled_den;

    if (!c || !out)
        return KBDBL_EINVAL;
    if (kbdbl_config_validate(c) != KBDBL_OK)
        return KBDBL_EINVAL;
    if (level > KBDBL_LEVEL_MAX)
        return KBDBL_ERANGE;
    period = kbdbl_period_cycles(c);
    /* on = round(period * level/255 * cap/1000) */
    scaled_den = (uint64_t)KBDBL_LEVEL_MAX * 1000u;
    on = (period * level * c->max_duty_permille + scaled_den / 2u) / scaled_den;
    if (on > period)
        on = period;
    if (level != 0 && on == 0)
        on = 1;                 /* a non-zero level must emit light */
    out->on = (uint32_t)on;
    out->off = (uint32_t)(period - on);
    return KBDBL_OK;
}

uint32_t kbdbl_pmgr_ps_request(uint32_t current, uint32_t target_state)
{
    return (current & ~KBDBL_PMGR_PS_TARGET_MASK) |
           (target_state & KBDBL_PMGR_PS_TARGET_MASK);
}

uint32_t kbdbl_pmgr_ps_actual(uint32_t value)
{
    return (value & KBDBL_PMGR_PS_ACTUAL_MASK) >> KBDBL_PMGR_PS_ACTUAL_SHIFT;
}

int kbdbl_pmgr_ps_raw_valid(uint32_t raw)
{
    if (raw == 0xFFFFFFFFu)
        return 0;
    if (raw & (KBDBL_PMGR_PS_UNDOCUMENTED_MASK | KBDBL_PMGR_PS_FORBIDDEN_MASK))
        return 0;
    return 1;
}

int kbdbl_pmgr_ps_target_write(uint32_t raw, uint32_t target, uint32_t *value)
{
    if (!value || !kbdbl_pmgr_ps_raw_valid(raw))
        return KBDBL_EINVAL;
    if (target != KBDBL_PMGR_PS_PWRGATE && target != 0x4u &&
        target != KBDBL_PMGR_PS_ACTIVE)
        return KBDBL_EINVAL;
    *value = kbdbl_pmgr_ps_request(raw, target);
    return KBDBL_OK;
}

int kbdbl_power_ok(uint32_t psta, int raw_known, uint32_t raw)
{
    if (psta != KBDBL_PMGR_PS_ACTIVE || !raw_known)
        return 0;
    if (!kbdbl_pmgr_ps_raw_valid(raw))
        return 0;
    return kbdbl_pmgr_ps_actual(raw) == KBDBL_PMGR_PS_ACTIVE;
}

/* ---- state machine ----------------------------------------------------- */

void kbdbl_state_init(struct kbdbl_state *s, const struct kbdbl_config *c)
{
    if (!s)
        return;
    s->user_level = (c && c->default_level <= KBDBL_LEVEL_MAX) ? c->default_level : 0;
    s->user_level_explicit = 0;
    s->host_level = 0;
    s->host_controlled = 0;
    s->in_d0 = 0;
    s->display = KBDBL_DISPLAY_ON;
    s->keyboard_idle = 0;
    s->last_report_id = 0;
    s->last_rgbi[0] = s->last_rgbi[1] = s->last_rgbi[2] = s->last_rgbi[3] = 0;
    s->report_count = 0;
}

uint32_t kbdbl_effective_level(const struct kbdbl_state *s,
                               const struct kbdbl_config *c)
{
    uint32_t level;

    if (!s || !c || !s->in_d0)
        return 0;
    if (s->display == KBDBL_DISPLAY_OFF)
        return 0;
    level = s->user_level > KBDBL_LEVEL_MAX ? KBDBL_LEVEL_MAX : s->user_level;
    /* While Windows owns the lamp and the user never chose a level, the
     * Dynamic Lighting slider spans the whole range (EXP2454). */
    if (s->host_controlled && !s->user_level_explicit)
        level = KBDBL_LEVEL_MAX;
    /* Windows Dynamic Lighting (HUTRR84 host control) scales the user level:
     * the Settings brightness slider and Fn+F5/F6 both act, and a user level
     * of 0 keeps the lamp off.  Validated on EXP2433: Windows takes control
     * at boot and sends Intensity 255, which must not mask the user level. */
    if (s->host_controlled) {
        uint32_t host = s->host_level > KBDBL_LEVEL_MAX ? KBDBL_LEVEL_MAX : s->host_level;
        level = (level * host + KBDBL_LEVEL_MAX / 2u) / KBDBL_LEVEL_MAX;
    }
    /* Idle-off (macOS "turn off after inactivity") applies in both modes. */
    if (s->keyboard_idle && c->idle_timeout_s != 0)
        return 0;
    if (s->display == KBDBL_DISPLAY_DIMMED)
        level = (level * c->dim_percent + 50u) / 100u;
    return level;
}

uint32_t kbdbl_user_level_select(int service_present, uint32_t service_value,
                                 int device_present, uint32_t device_value,
                                 int *migrate)
{
    if (migrate)
        *migrate = 0;
    if (service_present && service_value <= KBDBL_LEVEL_MAX)
        return service_value;
    if (device_present && device_value <= KBDBL_LEVEL_MAX) {
        if (migrate)
            *migrate = 1;
        return device_value;
    }
    return KBDBL_LEVEL_MAX + 1u;
}

int kbdbl_power_ref_decide(struct kbdbl_power_ref *ref, int wanted, int fault)
{
    if (!ref || ref->acquiring)
        return KBDBL_PREF_NONE;
    if (wanted && !ref->holding && !fault) {
        ref->holding = 1;
        ref->acquiring = 1;
        return KBDBL_PREF_ACQUIRE;
    }
    if (!wanted && ref->holding) {
        ref->holding = 0;
        return KBDBL_PREF_RELEASE;
    }
    return KBDBL_PREF_NONE;
}

int kbdbl_power_ref_acquired(struct kbdbl_power_ref *ref, int success)
{
    if (!ref)
        return 0;
    ref->acquiring = 0;
    if (!success)
        ref->holding = 0;
    return 1;
}

/* 0,1 then roughly geometric up to 255: 17 entries, 16 steps. */
static const uint8_t kbdbl_ladder[] = {
    0, 1, 2, 4, 6, 9, 13, 18, 25, 35, 48, 66, 90, 122, 160, 205, 255
};

uint32_t kbdbl_step_level(uint32_t level, int direction)
{
    const size_t n = sizeof(kbdbl_ladder) / sizeof(kbdbl_ladder[0]);
    size_t i;

    if (level > KBDBL_LEVEL_MAX)
        level = KBDBL_LEVEL_MAX;
    if (direction > 0) {
        for (i = 0; i < n; i++)
            if (kbdbl_ladder[i] > level)
                return kbdbl_ladder[i];
        return KBDBL_LEVEL_MAX;
    }
    if (direction < 0) {
        for (i = n; i-- > 0;)
            if (kbdbl_ladder[i] < level)
                return kbdbl_ladder[i];
        return 0;
    }
    return level;
}

static void plan_add(struct kbdbl_program *p, uint32_t offset, uint32_t value)
{
    p->writes[p->count].offset = offset;
    p->writes[p->count].value = value;
    p->count++;
}

int kbdbl_plan_transition(const struct kbdbl_config *c, uint32_t from,
                          uint32_t to, struct kbdbl_program *out)
{
    const struct kbdbl_pwm_ip *ip;
    int status;

    if (!c || !out || from > KBDBL_LEVEL_MAX || to > KBDBL_LEVEL_MAX)
        return KBDBL_EINVAL;
    out->cycles.on = 0;
    out->cycles.off = 0;
    out->count = 0;
    ip = kbdbl_pwm_ip_find(c->pwm_ip);
    if (!ip)
        return KBDBL_EUNSUPPORTED;
    if (to == 0) {
        /* AppleS5L8920XFPWM::stopPWM(false): CONTROL = 0. */
        if (from != 0)
            plan_add(out, ip->reg_control, ip->ctrl_stop);
        return KBDBL_OK;
    }
    if (from == to)
        return KBDBL_OK;
    status = kbdbl_level_to_cycles(c, to, &out->cycles);
    if (status != KBDBL_OK)
        return status;
    /* startPWM order: ON, OFF, then CONTROL = run, which also latches the
     * new cycle counts (UPDATE) while running. */
    plan_add(out, ip->reg_on_cycles, out->cycles.on);
    plan_add(out, ip->reg_off_cycles, out->cycles.off);
    plan_add(out, ip->reg_control, ip->ctrl_run);
    return KBDBL_OK;
}

static int geometry_valid(const struct kbdbl_geometry *g);

int kbdbl_config_from_words(const uint32_t *w, size_t count,
                            struct kbdbl_config *c, struct kbdbl_geometry *g)
{
    if (!w || !c || !g)
        return KBDBL_EINVAL;
    if (count < KBDBL_KCFG_WORDS)
        return KBDBL_ESHORT;
    c->contract_version = w[KBDBL_KCFG_VERSION];
    c->pwm_ip = w[KBDBL_KCFG_PWM_IP];
    c->channel = w[KBDBL_KCFG_CHANNEL];
    c->mmio_size = w[KBDBL_KCFG_MMIO_SIZE];
    c->clock_hz = w[KBDBL_KCFG_CLOCK_HZ];
    c->pwm_hz = w[KBDBL_KCFG_PWM_HZ];
    c->max_duty_permille = w[KBDBL_KCFG_MAX_DUTY_PERMILLE];
    c->default_level = w[KBDBL_KCFG_DEFAULT_LEVEL];
    c->dim_percent = w[KBDBL_KCFG_DIM_PERCENT];
    c->idle_timeout_s = w[KBDBL_KCFG_IDLE_TIMEOUT_S];
    g->width_um = w[KBDBL_KCFG_WIDTH_UM];
    g->height_um = w[KBDBL_KCFG_HEIGHT_UM];
    g->depth_um = w[KBDBL_KCFG_DEPTH_UM];
    g->update_interval_us = w[KBDBL_KCFG_UPDATE_INTERVAL_US];
    c->power_owner = w[KBDBL_KCFG_POWER_OWNER];
    c->ps_poll_ms = w[KBDBL_KCFG_PS_POLL_MS];
    if (kbdbl_config_validate(c) != KBDBL_OK)
        return KBDBL_EUNSUPPORTED;
    return geometry_valid(g) ? KBDBL_OK : KBDBL_ERANGE;
}

/* ---- HID LampArray ----------------------------------------------------- */

/* Usage IDs: Windows SDK 10.0.26100 shared/hidusage.h (page 0x59). */
const uint8_t kbdbl_lamparray_descriptor[] = {
    0x05, 0x59,                   /* Usage Page (Lighting and Illumination) */
    0x09, 0x01,                   /* Usage (LampArray) */
    0xA1, 0x01,                   /* Collection (Application) */
    0x15, 0x00,                   /*   Logical Minimum (0) */

    0x85, KBDBL_RID_ATTRIBUTES,   /*   Report ID 1 */
    0x09, 0x02,                   /*   Usage (LampArrayAttributesReport) */
    0xA1, 0x02,                   /*   Collection (Logical) */
    0x09, 0x03,                   /*     Usage (LampCount) */
    0x27, 0xFF, 0xFF, 0x00, 0x00, /*     Logical Maximum (65535) */
    0x75, 0x10, 0x95, 0x01,       /*     16 bits x 1 */
    0xB1, 0x03,                   /*     Feature (Cnst,Var,Abs) */
    0x09, 0x04, 0x09, 0x05, 0x09, 0x06, /* BoundingBox W, H, D (um) */
    0x09, 0x07,                   /*     Usage (LampArrayKind) */
    0x09, 0x08,                   /*     Usage (MinUpdateIntervalInMicroseconds) */
    0x27, 0xFF, 0xFF, 0xFF, 0x7F, /*     Logical Maximum (2147483647) */
    0x75, 0x20, 0x95, 0x05,       /*     32 bits x 5 */
    0xB1, 0x03,                   /*     Feature (Cnst,Var,Abs) */
    0xC0,                         /*   End Collection */

    0x85, KBDBL_RID_ATTR_REQUEST, /*   Report ID 2 */
    0x09, 0x20,                   /*   Usage (LampAttributesRequestReport) */
    0xA1, 0x02,
    0x09, 0x21,                   /*     Usage (LampId) */
    0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x01,
    0xB1, 0x02,                   /*     Feature (Data,Var,Abs) */
    0xC0,

    0x85, KBDBL_RID_ATTR_RESPONSE,/*   Report ID 3 */
    0x09, 0x22,                   /*   Usage (LampAttributesResponseReport) */
    0xA1, 0x02,
    0x09, 0x21,                   /*     Usage (LampId) */
    0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x01,
    0xB1, 0x02,
    0x09, 0x23, 0x09, 0x24, 0x09, 0x25, /* Position X, Y, Z (um) */
    0x09, 0x27,                   /*     Usage (UpdateLatencyInMicroseconds) */
    0x09, 0x26,                   /*     Usage (LampPurposes) */
    0x27, 0xFF, 0xFF, 0xFF, 0x7F,
    0x75, 0x20, 0x95, 0x05,
    0xB1, 0x02,
    0x09, 0x28, 0x09, 0x29, 0x09, 0x2A, 0x09, 0x2B, /* R, G, B, Intensity level counts */
    0x26, 0xFF, 0x00,             /*     Logical Maximum (255) */
    0x75, 0x08, 0x95, 0x04,
    0xB1, 0x02,
    0x09, 0x2C,                   /*     Usage (IsProgrammable) */
    0x09, 0x2D,                   /*     Usage (InputBinding) */
    0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x02,
    0xB1, 0x02,
    0xC0,

    0x85, KBDBL_RID_MULTI_UPDATE, /*   Report ID 4 */
    0x09, 0x50,                   /*   Usage (LampMultiUpdateReport) */
    0xA1, 0x02,
    0x09, 0x03,                   /*     Usage (LampCount): max = 1 slot */
    0x09, 0x55,                   /*     Usage (LampUpdateFlags): Complete = 1 */
    0x25, 0x01,                   /*     Logical Maximum (1) */
    0x75, 0x08, 0x95, 0x02,
    0xB1, 0x02,
    0x09, 0x21,                   /*     Usage (LampId) */
    0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x01,
    0xB1, 0x02,
    0x09, 0x51, 0x09, 0x52, 0x09, 0x53, 0x09, 0x54, /* R, G, B, I channels */
    0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x04,
    0xB1, 0x02,
    0xC0,

    0x85, KBDBL_RID_RANGE_UPDATE, /*   Report ID 5 */
    0x09, 0x60,                   /*   Usage (LampRangeUpdateReport) */
    0xA1, 0x02,
    0x09, 0x55,                   /*     Usage (LampUpdateFlags) */
    0x25, 0x01,                   /*     Logical Maximum (1) */
    0x75, 0x08, 0x95, 0x01,
    0xB1, 0x02,
    0x09, 0x61, 0x09, 0x62,       /*     Usage (LampIdStart, LampIdEnd) */
    0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x75, 0x10, 0x95, 0x02,
    0xB1, 0x02,
    0x09, 0x51, 0x09, 0x52, 0x09, 0x53, 0x09, 0x54,
    0x26, 0xFF, 0x00,
    0x75, 0x08, 0x95, 0x04,
    0xB1, 0x02,
    0xC0,

    0x85, KBDBL_RID_CONTROL,      /*   Report ID 6 */
    0x09, 0x70,                   /*   Usage (LampArrayControlReport) */
    0xA1, 0x02,
    0x09, 0x71,                   /*     Usage (AutonomousMode) */
    0x25, 0x01,                   /*     Logical Maximum (1) */
    0x75, 0x08, 0x95, 0x01,
    0xB1, 0x02,
    0xC0,

    0xC0                          /* End Collection */
};

const size_t kbdbl_lamparray_descriptor_len = sizeof(kbdbl_lamparray_descriptor);

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static int geometry_valid(const struct kbdbl_geometry *g)
{
    return g && g->width_um && g->height_um && g->depth_um &&
           g->width_um <= 0x7FFFFFFFu && g->height_um <= 0x7FFFFFFFu &&
           g->depth_um <= 0x7FFFFFFFu && g->update_interval_us <= 0x7FFFFFFFu;
}

int kbdbl_build_attributes(const struct kbdbl_geometry *g,
                           uint8_t *b, size_t length)
{
    if (!geometry_valid(g) || !b)
        return KBDBL_EINVAL;
    if (length < KBDBL_ATTRIBUTES_REPORT_LEN)
        return KBDBL_ESHORT;
    b[0] = KBDBL_RID_ATTRIBUTES;
    put16(b + 1, 1);                       /* one lamp: single PWM zone */
    put32(b + 3, g->width_um);
    put32(b + 7, g->height_um);
    put32(b + 11, g->depth_um);
    put32(b + 15, KBDBL_LAMPARRAY_KIND_KEYBOARD);
    put32(b + 19, g->update_interval_us);
    return KBDBL_OK;
}

int kbdbl_build_lamp_attributes(const struct kbdbl_geometry *g, uint16_t lamp_id,
                                uint8_t *b, size_t length)
{
    if (!geometry_valid(g) || !b)
        return KBDBL_EINVAL;
    if (length < KBDBL_ATTR_RESPONSE_REPORT_LEN)
        return KBDBL_ESHORT;
    if (lamp_id != 0)
        return KBDBL_ERANGE;
    b[0] = KBDBL_RID_ATTR_RESPONSE;
    put16(b + 1, lamp_id);
    put32(b + 3, g->width_um / 2u);        /* centre of the deck */
    put32(b + 7, g->height_um / 2u);
    put32(b + 11, g->depth_um / 2u);
    put32(b + 15, g->update_interval_us);  /* update latency */
    put32(b + 19, KBDBL_LAMP_PURPOSE_CONTROL);
    /* ATOMIC CONTRACT (with kbdbl_rgbi_to_level), HUTRR84 3.2.4 / 3.4:
     * a programmable lamp (IsProgrammable = 1) with 255 settable levels per
     * colour channel and 255 overall-intensity levels; the host sends RGBI
     * in LampMulti/RangeUpdate with every channel <= its LevelCount.  The
     * hardware is one white PWM channel, so the lamp's brightness is the
     * brightest colour channel scaled by intensity.  EXP2454: declared as a
     * FixedColor lamp with R/G/B LevelCount 1, the Windows Dynamic Lighting
     * slider reached us only as 0 or 255. */
    b[23] = KBDBL_INTENSITY_LEVELS;        /* RedLevelCount   */
    b[24] = KBDBL_INTENSITY_LEVELS;        /* GreenLevelCount */
    b[25] = KBDBL_INTENSITY_LEVELS;        /* BlueLevelCount  */
    b[26] = KBDBL_INTENSITY_LEVELS;        /* IntensityLevelCount */
    b[27] = 1;                             /* IsProgrammable */
    b[28] = 0;                             /* InputBinding: none (whole deck) */
    return KBDBL_OK;
}

int kbdbl_parse_attr_request(const uint8_t *b, size_t length, uint16_t *lamp_id)
{
    if (!b || !lamp_id)
        return KBDBL_EINVAL;
    if (length < KBDBL_ATTR_REQUEST_REPORT_LEN || b[0] != KBDBL_RID_ATTR_REQUEST)
        return KBDBL_ESHORT;
    *lamp_id = (uint16_t)get16(b + 1);
    return KBDBL_OK;
}

uint32_t kbdbl_rgbi_to_level(uint8_t r, uint8_t g, uint8_t b, uint8_t i)
{
    /* ATOMIC CONTRACT with kbdbl_build_lamp_attributes: level =
     * round(max(R,G,B) x I / 255) for a white lamp with 255 levels per
     * channel, so a slider encoded in the colour channels or in intensity
     * is graded either way; any colour renders white at its strongest
     * channel. */
    uint32_t m = r;

    if (g > m)
        m = g;
    if (b > m)
        m = b;
    return (m * i + KBDBL_LEVEL_MAX / 2u) / KBDBL_LEVEL_MAX;
}

static void record_report(struct kbdbl_state *s, uint8_t id, const uint8_t *rgbi)
{
    s->last_report_id = id;
    s->last_rgbi[0] = rgbi[0];
    s->last_rgbi[1] = rgbi[1];
    s->last_rgbi[2] = rgbi[2];
    s->last_rgbi[3] = rgbi[3];
    s->report_count++;
}

int kbdbl_apply_multi_update(struct kbdbl_state *s, const uint8_t *b, size_t length)
{
    if (!s || !b)
        return KBDBL_EINVAL;
    if (length < KBDBL_MULTI_UPDATE_REPORT_LEN || b[0] != KBDBL_RID_MULTI_UPDATE)
        return KBDBL_ESHORT;
    record_report(s, b[0], b + 5);
    /* HUTRR84 3.4.1: any error rejects the whole report. */
    if (b[1] > 1 || b[2] > 1)
        return KBDBL_ERANGE;
    if (b[1] == 1 && get16(b + 3) != 0)    /* LampId >= LampCount */
        return KBDBL_ERANGE;
    if (b[1] == 0 || !s->host_controlled)  /* no slots / autonomous: ignore */
        return KBDBL_OK;
    s->host_level = kbdbl_rgbi_to_level(b[5], b[6], b[7], b[8]);
    return KBDBL_OK;
}

int kbdbl_apply_range_update(struct kbdbl_state *s, const uint8_t *b, size_t length)
{
    uint32_t start, end;

    if (!s || !b)
        return KBDBL_EINVAL;
    if (length < KBDBL_RANGE_UPDATE_REPORT_LEN || b[0] != KBDBL_RID_RANGE_UPDATE)
        return KBDBL_ESHORT;
    record_report(s, b[0], b + 6);
    start = get16(b + 2);
    end = get16(b + 4);
    if (b[1] > 1 || start > end || end != 0) /* ids must be < LampCount (1) */
        return KBDBL_ERANGE;
    if (!s->host_controlled)
        return KBDBL_OK;
    s->host_level = kbdbl_rgbi_to_level(b[6], b[7], b[8], b[9]);
    return KBDBL_OK;
}

int kbdbl_apply_control(struct kbdbl_state *s, const uint8_t *b, size_t length)
{
    if (!s || !b)
        return KBDBL_EINVAL;
    if (length < KBDBL_CONTROL_REPORT_LEN || b[0] != KBDBL_RID_CONTROL)
        return KBDBL_ESHORT;
    if (b[1] > 1)
        return KBDBL_ERANGE;
    /* HUTRR84 3.3.1: on disable the lamp keeps the last device-set state
     * until the host updates it (host level starts at unity gain, so the
     * effective level is unchanged); enabling or disabling twice is a no-op. */
    if (b[1] == 0 && !s->host_controlled)
        s->host_level = KBDBL_LEVEL_MAX;   /* unity: lamp keeps its level */
    s->host_controlled = (b[1] == 0);
    return KBDBL_OK;
}
