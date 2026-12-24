/*
 * SpkShadowRcpt v1: the speaker protection model (speaker_protection.c) run as a SHADOW on the captured V/I sense
 * chunks.  First step from "sense is captured" to "sense protects": the model sees real hardware data while the
 * volume stays under the compile-time stage ceiling.  It has its own sp_ctx, never the supervisor's; it never drives
 * the volume, the amplifiers, SDZ or the speaker model, and a fault in it is only counted.
 *
 * Differences from the protecting instance, on purpose: it starts at the worst-case temperature at every sense start,
 * and after a fault it restarts (worst case again) so that one run shows whether faults repeat.
 */
#pragma once

#include "apple_audio_hw.h"
#include "speaker_protection.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_SHD_VERSION 1u

struct aa_shd_spk {
    int32_t coil_mdeg;       /* after the last chunk */
    int32_t coil_max_mdeg;   /* over the run, the start value included */
    int32_t magnet_mdeg;
    int32_t magnet_max_mdeg;
    int32_t power_uw;        /* electrical power, mean of the last ACTIVE chunk */
    int32_t power_max_uw;    /* largest ACTIVE chunk mean */
    int32_t power_min_uw;    /* smallest ACTIVE chunk mean (negative: V and I do not belong together) */
    int32_t gain_cdb;        /* the limit the model would set now (centi-dB) */
    int32_t gain_min_cdb;    /* its strongest attenuation in the run */
};

struct aa_shd_rcpt {
    uint32_t version;        /* AA_SHD_VERSION */
    uint32_t bytes;          /* AA_SHD_BYTES */
    uint32_t starts;
    uint32_t chunks;
    uint32_t active_chunks;
    uint32_t short_chunks;   /* wrong length or no data: not fed */
    uint32_t faults;
    uint32_t last_fault;     /* enum sp_fault */
    uint32_t fault_chunk;    /* chunk number of the last fault */
    uint32_t state;          /* enum sp_state after the last chunk */
    struct aa_shd_spk spk[SP_MAX_SPEAKERS];
};
#define AA_SHD_BYTES (10u * 4u + SP_MAX_SPEAKERS * 36u)

struct aa_shd {
    struct sp_ctx sp;
    const struct sp_model_params *p; /* NULL: not running */
    int playing;
};

/* A sense start: a new run (only `starts` is kept, so the receipt must be zeroed once before the first start). */
void AaShdStart(struct aa_shd *s, struct aa_shd_rcpt *r, const struct sp_model_params *p, uint64_t now_ticks);
/* One captured chunk (AA_SENSE_CHUNK_FRAMES frames of AA_SENSE_CHANNELS); `active`: the amps were ACTIVE over it. */
void AaShdChunk(struct aa_shd *s, struct aa_shd_rcpt *r, const int16_t *frames, uint32_t nframes, int active,
                uint64_t now_ticks);

#ifdef __cplusplus
}
#endif
