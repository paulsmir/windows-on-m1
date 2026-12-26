/* SPDX-License-Identifier: MIT */
#include "axd_targets.h"

static uint32_t min_u32(uint32_t a, uint32_t b)
{
    return a < b ? a : b;
}

void axd_targets_init(struct axd_targets *s, const struct axd_targets_config *cfg,
                      const struct axd_mode *panel_mode)
{
    uint32_t i;

    for (i = 0; i < AXD_TARGETS_MAX; i++)
        s->t[i] = (struct axd_target){0};
    s->cfg = *cfg;
    s->count = 1;
    if (cfg->multi_display && cfg->instances > 1)
        s->count = min_u32(cfg->instances, AXD_TARGETS_MAX);
    s->t[0].connected = true;
    s->t[0].mode_count = 1;
    s->t[0].modes[0] = *panel_mode;
}

bool axd_targets_child(const struct axd_targets *s, uint32_t uid, struct axd_child *out)
{
    if (uid >= s->count)
        return false;
    out->child_uid = uid;
    out->acpi_uid = 0;
    out->instance = uid;
    /* child 0 keeps today's descriptor exactly (display.c:74-88) */
    out->output = uid ? AXD_OUTPUT_DISPLAYPORT_EXTERNAL : AXD_OUTPUT_INTERNAL;
    out->hpd = AXD_HPD_INTERRUPTIBLE;
    return true;
}

bool axd_targets_source_ok(const struct axd_targets *s, uint32_t source)
{
    return source < s->count;
}

bool axd_targets_target_ok(const struct axd_targets *s, uint32_t target)
{
    return target < s->count;
}

bool axd_targets_path_ok(const struct axd_targets *s, uint32_t source, uint32_t target)
{
    if (!axd_targets_source_ok(s, source) || !axd_targets_target_ok(s, target))
        return false;
    if (!s->t[target].connected)
        return false;
    return source == target || (s->cfg.clone && source == 0);
}

static bool same_modes(const struct axd_target *t, const struct axd_mode *m, uint32_t n)
{
    uint32_t i;

    if (t->mode_count != n)
        return false;
    for (i = 0; i < n; i++)
        if (t->modes[i].width != m[i].width || t->modes[i].height != m[i].height ||
            t->modes[i].refresh_mhz != m[i].refresh_mhz)
            return false;
    return true;
}

bool axd_targets_connector(struct axd_targets *s, uint32_t target, bool connected,
                           uint32_t mode_seq, const struct axd_mode *modes, uint32_t count)
{
    struct axd_target *t;
    bool notify;
    uint32_t i, n;

    if (!target || !axd_targets_target_ok(s, target))
        return false; /* the panel never changes through the connector block */
    t = &s->t[target];
    n = connected ? min_u32(count, AXD_TARGETS_MAX_MODES) : 0;
    notify = t->connected != connected ||
             (connected && (t->mode_seq != mode_seq || !same_modes(t, modes, n)));
    t->connected = connected;
    t->mode_seq = connected ? mode_seq : 0;
    t->mode_count = n;
    for (i = 0; i < n; i++)
        t->modes[i] = modes[i];
    if (!connected || notify) {
        /* a new sink or a new list: Windows recommits */
        t->committed = false;
        t->visible = false;
    }
    return notify;
}

bool axd_targets_mode_ok(const struct axd_targets *s, uint32_t target, const struct axd_mode *m)
{
    const struct axd_target *t;
    uint32_t i;

    if (!axd_targets_target_ok(s, target))
        return false;
    t = &s->t[target];
    for (i = 0; i < t->mode_count; i++)
        if (t->modes[i].width == m->width && t->modes[i].height == m->height &&
            t->modes[i].refresh_mhz == m->refresh_mhz)
            return true;
    return false;
}

static uint32_t dist60(uint32_t mhz)
{
    return mhz > 60000u ? mhz - 60000u : 60000u - mhz;
}

bool axd_targets_preferred(const struct axd_targets *s, uint32_t target, struct axd_mode *out)
{
    const struct axd_target *t;
    uint32_t i, best = AXD_TARGET_ANY;

    if (!axd_targets_target_ok(s, target))
        return false;
    t = &s->t[target];
    for (i = 0; i < t->mode_count; i++) {
        const struct axd_mode *m = &t->modes[i];
        uint64_t area = (uint64_t)m->width * m->height, barea;
        if (!area)
            continue;
        if (best == AXD_TARGET_ANY) {
            best = i;
            continue;
        }
        barea = (uint64_t)t->modes[best].width * t->modes[best].height;
        if (area > barea ||
            (area == barea && dist60(m->refresh_mhz) < dist60(t->modes[best].refresh_mhz)))
            best = i;
    }
    if (best == AXD_TARGET_ANY)
        return false;
    *out = t->modes[best];
    return true;
}

bool axd_targets_commit(struct axd_targets *s, uint32_t source, uint32_t target,
                        const struct axd_mode *m)
{
    struct axd_target *t;

    if (!axd_targets_path_ok(s, source, target) || !axd_targets_mode_ok(s, target, m))
        return false;
    t = &s->t[target];
    t->committed = true;
    t->source = source;
    t->mode = *m;
    t->visible = true;
    return true;
}

uint32_t axd_targets_present_mask(const struct axd_targets *s, uint32_t source)
{
    uint32_t i, mask = 0;

    for (i = 0; i < s->count; i++)
        if (s->t[i].committed && s->t[i].connected && s->t[i].source == source)
            mask |= 1u << i;
    return mask;
}

uint32_t axd_targets_vsync_target(const struct axd_targets *s, uint32_t instance)
{
    return instance < s->count ? instance : 0u;
}

uint32_t axd_targets_post_target(const struct axd_targets *s, uint32_t target_id)
{
    (void)s;
    (void)target_id;
    return 0u;
}
