/* SPDX-License-Identifier: MIT */
/*
 * Display targets of the AppleAgx KMD as data (TBX-S2a design,
 * docs/drivers/tb-extdisplay/KMD_SECOND_TARGET.md).
 *
 * Today the KMD (pkg/next 04fe217c2) hard-codes one source and one child
 * and rejects every source/target id other than 0 in about 20 places.  This
 * model is the single table those places would consult instead: counts,
 * child descriptors, path admission (identity and clone), per-target mode
 * and commit state, vsync and release mapping, and the hot-plug decision.
 * It is WDK-free (stdint/stdbool only) so the decisions are host-tested;
 * the KMD maps the AXD_* enums onto D3DKMDT_* values.
 *
 * Default is byte-for-byte today's behaviour: with the switch off (or the
 * broker advertising one instance) there is exactly one source, one child
 * (internal, ChildUid 0) and only path 0 -> 0 is admitted.
 */
#ifndef AXD_TARGETS_H
#define AXD_TARGETS_H

#include <stdbool.h>
#include <stdint.h>

#define AXD_TARGETS_MAX 4u
#define AXD_TARGETS_MAX_MODES 32u
#define AXD_TARGET_ANY 0xffffffffu /* D3DDDI_ID_UNINITIALIZED style id */

enum axd_output {
    AXD_OUTPUT_INTERNAL = 0,             /* D3DKMDT_VOT_INTERNAL */
    AXD_OUTPUT_DISPLAYPORT_EXTERNAL = 1, /* D3DKMDT_VOT_DISPLAYPORT_EXTERNAL */
};

enum axd_hpd {
    AXD_HPD_INTERRUPTIBLE = 0,  /* HpdAwarenessInterruptible (today's child 0) */
    AXD_HPD_ALWAYS_CONNECTED = 1,
};

struct axd_targets_config {
    bool multi_display;  /* registry switch, off by default */
    uint32_t instances;  /* broker CAP_DISPLAY_INSTANCES (1 = panel only) */
    bool clone;          /* admit source 0 -> every target (Duplicate) */
};

struct axd_child {
    uint32_t child_uid;
    uint32_t acpi_uid;
    enum axd_output output;
    enum axd_hpd hpd;
    uint32_t instance; /* broker instance that scans this target */
};

struct axd_mode {
    uint32_t width, height;
    uint32_t refresh_mhz;
};

struct axd_target {
    bool connected;
    uint32_t mode_seq; /* connector block MODE_LIST_SEQ the list came from */
    uint32_t mode_count;
    struct axd_mode modes[AXD_TARGETS_MAX_MODES];
    /* committed state (CommitVidPn) */
    bool committed;
    uint32_t source;
    struct axd_mode mode;
    bool visible;
};

struct axd_targets {
    struct axd_targets_config cfg;
    uint32_t count; /* sources == children == targets */
    struct axd_target t[AXD_TARGETS_MAX];
};

/* Counts for DxgkDdiStartDevice: 1 unless the switch is on and the broker
 * has more than one instance (capped at AXD_TARGETS_MAX).  Target 0 starts
 * connected with the panel's single mode. */
void axd_targets_init(struct axd_targets *s, const struct axd_targets_config *cfg,
                      const struct axd_mode *panel_mode);

/* DxgkDdiQueryChildRelations entry <uid>; false past the count. */
bool axd_targets_child(const struct axd_targets *s, uint32_t uid, struct axd_child *out);

/* Valid source / target ids (the ~20 "!= 0" checks). */
bool axd_targets_source_ok(const struct axd_targets *s, uint32_t source);
bool axd_targets_target_ok(const struct axd_targets *s, uint32_t target);

/* VidPN path admission: identity paths always; source 0 to another target
 * only with clone; never a disconnected external target. */
bool axd_targets_path_ok(const struct axd_targets *s, uint32_t source, uint32_t target);

/* Connector block update of target <target> (from the broker instance page):
 * returns true when the KMD must call DxgkCbIndicateChildStatus (connection
 * changed, or the mode list changed while connected).  A disconnect drops
 * the committed state of that target. */
bool axd_targets_connector(struct axd_targets *s, uint32_t target, bool connected,
                           uint32_t mode_seq, const struct axd_mode *modes, uint32_t count);

/* Mode admission for a target (IsSupportedVidPn / CommitVidPn). */
bool axd_targets_mode_ok(const struct axd_targets *s, uint32_t target, const struct axd_mode *m);

/* Preferred mode (RecommendMonitorModes): the largest area, then the
 * refresh nearest 60 Hz, then the earlier entry; false with no modes. */
bool axd_targets_preferred(const struct axd_targets *s, uint32_t target, struct axd_mode *out);

/* CommitVidPn for one path; false (state unchanged) when not admitted. */
bool axd_targets_commit(struct axd_targets *s, uint32_t source, uint32_t target,
                        const struct axd_mode *m);

/* Targets a present on <source> goes to (bit mask), from the committed
 * paths: one bit normally, several in clone. */
uint32_t axd_targets_present_mask(const struct axd_targets *s, uint32_t source);

/* Vsync interrupt of broker instance <instance> -> VidPnTargetId. */
uint32_t axd_targets_vsync_target(const struct axd_targets *s, uint32_t instance);

/* DxgkDdiStopDeviceAndReleasePostDisplayOwnership: the POST display is
 * always the internal panel (target 0), whatever TargetId Windows passes;
 * external pipes are blanked by m1n1 (the mirror/instance falls back to
 * the GOP surface), not handed to the next owner. */
uint32_t axd_targets_post_target(const struct axd_targets *s, uint32_t target_id);

#endif
