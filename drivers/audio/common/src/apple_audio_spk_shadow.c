/* SpkShadowRcpt v1; see apple_audio_spk_shadow.h.  Integer arithmetic only (runs in the ADMAC DPC). */
#include "apple_audio_spk_shadow.h"

typedef char aa_shd_size_check[(sizeof(struct aa_shd_rcpt) == AA_SHD_BYTES) ? 1 : -1];

static int32_t Mdeg(int64_t ndeg)
{
    return (int32_t)(ndeg / 1000000ll);
}

static void Restart(struct aa_shd *s, uint64_t now)
{
    (void)SpInit(&s->sp, s->p, 0); /* never "cold": the worst-case start */
    SpSense(&s->sp, 1, now);
    s->playing = 0;
}

static void Temperatures(const struct aa_shd *s, struct aa_shd_rcpt *r)
{
    uint32_t i;

    for (i = 0; i < s->p->speaker_count && i < SP_MAX_SPEAKERS; i++) {
        struct aa_shd_spk *o = &r->spk[i];
        o->coil_mdeg = Mdeg(s->sp.s[i].t_coil_ndeg);
        o->magnet_mdeg = Mdeg(s->sp.s[i].t_magnet_ndeg);
        o->gain_cdb = s->sp.s[i].gain_cdb;
        if (o->coil_mdeg > o->coil_max_mdeg)
            o->coil_max_mdeg = o->coil_mdeg;
        if (o->magnet_mdeg > o->magnet_max_mdeg)
            o->magnet_max_mdeg = o->magnet_mdeg;
        if (o->gain_cdb < o->gain_min_cdb)
            o->gain_min_cdb = o->gain_cdb;
    }
    r->state = (uint32_t)s->sp.state;
}

void AaShdStart(struct aa_shd *s, struct aa_shd_rcpt *r, const struct sp_model_params *p, uint64_t now_ticks)
{
    uint32_t i, starts;

    if (!s || !r)
        return;
    starts = r->starts + 1u;
    {
        unsigned char *b = (unsigned char *)r;
        for (i = 0; i < sizeof(*r); i++)
            b[i] = 0;
    }
    r->version = AA_SHD_VERSION;
    r->bytes = AA_SHD_BYTES;
    r->starts = starts;
    s->p = p;
    if (!p || SpInit(&s->sp, p, 0) == SP_STATE_FAULT || p->channels != AA_SENSE_CHANNELS) {
        s->p = NULL;
        r->last_fault = (uint32_t)SP_FAULT_BAD_PARAMS;
        return;
    }
    Restart(s, now_ticks);
    Temperatures(s, r);
}

static int32_t ChunkPower(const struct sp_speaker_params *q, const int16_t *f)
{
    int64_t scale = (int64_t)q->vs_scale_milli * q->is_scale_milli, sum = 0;
    uint32_t n;

    for (n = 0; n < AA_SENSE_CHUNK_FRAMES; n++, f += AA_SENSE_CHANNELS)
        sum += ((int64_t)f[q->vs_chan] * f[q->is_chan] * scale) >> 30;
    return (int32_t)(sum / (int64_t)AA_SENSE_CHUNK_FRAMES);
}

void AaShdChunk(struct aa_shd *s, struct aa_shd_rcpt *r, const int16_t *frames, uint32_t nframes, int active,
                uint64_t now_ticks)
{
    uint32_t i;

    if (!s || !r || !s->p)
        return;
    if (!frames || nframes != AA_SENSE_CHUNK_FRAMES) {
        r->short_chunks++;
        return;
    }
    if ((active != 0) != s->playing) {
        s->playing = active != 0;
        SpPlayback(&s->sp, s->playing, now_ticks);
    }
    (void)SpProcessBlock(&s->sp, frames, nframes, s->p->sample_rate, now_ticks);
    r->chunks++;
    Temperatures(s, r);
    if (active) {
        for (i = 0; i < s->p->speaker_count && i < SP_MAX_SPEAKERS; i++) {
            struct aa_shd_spk *o = &r->spk[i];
            o->power_uw = ChunkPower(&s->p->spk[i], frames);
            if (!r->active_chunks || o->power_uw > o->power_max_uw)
                o->power_max_uw = o->power_uw;
            if (!r->active_chunks || o->power_uw < o->power_min_uw)
                o->power_min_uw = o->power_uw;
        }
        r->active_chunks++;
    }
    if (s->sp.state == SP_STATE_FAULT) {
        r->faults++;
        r->last_fault = (uint32_t)s->sp.fault;
        r->fault_chunk = r->chunks;
        Restart(s, now_ticks);
    }
}
