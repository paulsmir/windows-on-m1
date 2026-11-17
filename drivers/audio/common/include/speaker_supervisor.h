/*
 * Speaker supervisor: the only producer of amplifier register writes.
 *
 * It owns the protection context (speaker_protection.h) and turns stream
 * events, V/I sense blocks, the watchdog tick and amp fault reads into plans
 * for the amp backend.  Invariants (host-tested):
 *   - the digital-volume register is only ever SpAmpDvcReg(ctx, ...);
 *   - an amp is never put in ACTIVE unless the stream runs and no fault is
 *     latched; in FAULT every amp is driven to SHUTDOWN and the SDZ request
 *     is raised (m1n1 drops the line);
 *   - amp gain never exceeds the machine cap (backend clamp + params check).
 */
#pragma once

#include "apple_audio_codecs.h"
#include "apple_audio_machine.h"
#include "speaker_protection.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SS_MAX_AMPS 2u

enum ss_state {
    SS_OFF = 0,     /* amps in shutdown, no stream */
    SS_RUNNING = 1, /* stream + sense running, amps ACTIVE, volume per protection */
    SS_FAULT = 2    /* latched: amps shut down, SDZ low requested */
};

struct ss_ctx {
    struct sp_ctx prot;
    const struct aa_amp_ops *amp;
    uint32_t amp_count;
    enum ss_state state;
    uint32_t last_dvc[SS_MAX_AMPS]; /* 0xffffffff = unknown, forces a write */
    int32_t user_gain_cdb;
    int sdz_low_requested;
};

/* Init from the machine table; fails closed (state FAULT) without protection
 * parameters or an amp backend. */
enum ss_state SsInit(struct ss_ctx *ss, const struct aa_machine *m, int cold_boot);
/* Stream start: amps ACTIVE at the lock floor; the volume opens only once
 * sense blocks keep the protection PROTECTED. */
int SsStart(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan);
int SsStop(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan);
int SsSenseBlock(struct ss_ctx *ss, const int16_t *frames, uint32_t nframes, uint32_t rate,
                 uint64_t now, struct aa_plan *plan);
int SsTick(struct ss_ctx *ss, uint64_t now, struct aa_plan *plan);
int SsSetUserVolume(struct ss_ctx *ss, int32_t gain_cdb, struct aa_plan *plan);
int SsAmpLatched(struct ss_ctx *ss, uint32_t amp, uint8_t lat0, uint8_t lat1, struct aa_plan *plan);

#ifdef __cplusplus
}
#endif
