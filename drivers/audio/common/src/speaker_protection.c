/*
 * Speaker protection (see speaker_protection.h, DESIGN.md section 4).
 * Integer-only: safe to run at DISPATCH_LEVEL without FP state handling.
 */
#include "speaker_protection.h"
#include "apple_audio_machine.h"

#define SP_TICKS_PER_SEC 10000000ull
#define SP_TICKS_PER_MS 10000ull
#define SP_GAP_STEP_MS 100u
#define SP_MAX_GAP_STEPS 8000u
#define SP_DELTA_CLAMP 4000000000000ll /* 4000 degC in ndeg */
#define SP_NEG_POWER_LIMIT_UW (-10000ll) /* -0.01 W */
#define SP_MAX_BLOCK_FRAMES 65536u

static uint32_t Fnv(uint32_t h, uint32_t v)
{
    uint32_t i;
    for (i = 0; i < 4u; i++) {
        h ^= (v >> (8u * i)) & 0xffu;
        h *= 16777619u;
    }
    return h;
}

uint32_t SpParamsChecksum(const struct sp_model_params *p)
{
    uint32_t h = 2166136261u, i;

    if (!p)
        return 0;
    h = Fnv(h, p->contract_version);
    h = Fnv(h, p->speaker_count);
    h = Fnv(h, p->channels);
    h = Fnv(h, p->sample_rate);
    h = Fnv(h, (uint32_t)p->t_ambient_mdeg);
    h = Fnv(h, (uint32_t)p->t_hysteresis_mdeg);
    h = Fnv(h, (uint32_t)p->t_window_mdeg);
    h = Fnv(h, p->amp_gain_step);
    h = Fnv(h, p->amp_gain_cap_step);
    h = Fnv(h, (uint32_t)p->min_gain_cdb);
    h = Fnv(h, p->lock_timeout_ms);
    for (i = 0; i < SP_MAX_SPEAKERS; i++) {
        const struct sp_speaker_params *s = &p->spk[i];
        h = Fnv(h, (uint32_t)s->tr_coil_mdeg_per_w);
        h = Fnv(h, (uint32_t)s->tr_magnet_mdeg_per_w);
        h = Fnv(h, (uint32_t)s->tau_coil_ms);
        h = Fnv(h, (uint32_t)s->tau_magnet_ms);
        h = Fnv(h, (uint32_t)s->t_limit_mdeg);
        h = Fnv(h, (uint32_t)s->t_headroom_mdeg);
        h = Fnv(h, (uint32_t)s->z_nominal_mohm);
        h = Fnv(h, (uint32_t)s->is_scale_milli);
        h = Fnv(h, (uint32_t)s->vs_scale_milli);
        h = Fnv(h, s->is_chan);
        h = Fnv(h, s->vs_chan);
    }
    return h;
}

static int ParamsValid(const struct sp_model_params *p)
{
    uint32_t i;

    if (!p || p->contract_version != 1u || p->speaker_count < 1u ||
        p->speaker_count > SP_MAX_SPEAKERS || p->channels < 2u * p->speaker_count ||
        p->channels > 16u || p->sample_rate < 8000u || p->sample_rate > 192000u ||
        p->t_window_mdeg <= 0 || p->t_hysteresis_mdeg < 0 ||
        p->amp_gain_step > p->amp_gain_cap_step || p->min_gain_cdb > 0 ||
        p->min_gain_cdb < -6000 || p->lock_timeout_ms < 1u || p->lock_timeout_ms > 1000u)
        return 0;
    for (i = 0; i < p->speaker_count; i++) {
        const struct sp_speaker_params *s = &p->spk[i];
        if (s->tr_coil_mdeg_per_w <= 0 || s->tr_magnet_mdeg_per_w <= 0 ||
            s->tau_coil_ms <= 0 || s->tau_magnet_ms <= s->tau_coil_ms ||
            s->t_headroom_mdeg < 0 || s->z_nominal_mohm <= 0 || s->is_scale_milli <= 0 ||
            s->vs_scale_milli <= 0 || s->is_chan >= p->channels || s->vs_chan >= p->channels ||
            s->is_chan == s->vs_chan ||
            s->t_limit_mdeg - p->t_window_mdeg <= p->t_ambient_mdeg)
            return 0;
    }
    return 1;
}

static void Alpha(uint64_t step_num, uint64_t step_den_times_tau_plus, uint64_t out[2])
{
    /* alpha = step / (tau + step) in Q32: [0] rounded down, [1] rounded up. */
    out[0] = (step_num << 32) / step_den_times_tau_plus;
    out[1] = ((step_num << 32) + step_den_times_tau_plus - 1u) / step_den_times_tau_plus;
}

static void ComputeAlphas(struct sp_ctx *ctx, uint32_t rate)
{
    uint32_t i;
    for (i = 0; i < ctx->p->speaker_count; i++) {
        const struct sp_speaker_params *s = &ctx->p->spk[i];
        /* step = 1/rate s; tau in ms: alpha = 1000 / (rate*tau_ms + 1000). */
        Alpha(1000u, (uint64_t)rate * (uint64_t)s->tau_coil_ms + 1000u, ctx->alpha_coil_q32[i]);
        Alpha(1000u, (uint64_t)rate * (uint64_t)s->tau_magnet_ms + 1000u, ctx->alpha_magnet_q32[i]);
        Alpha(SP_GAP_STEP_MS, (uint64_t)s->tau_coil_ms + SP_GAP_STEP_MS, ctx->gap_alpha_coil_q32[i]);
        Alpha(SP_GAP_STEP_MS, (uint64_t)s->tau_magnet_ms + SP_GAP_STEP_MS, ctx->gap_alpha_magnet_q32[i]);
    }
}

static int64_t MdegToNdeg(int32_t mdeg)
{
    return (int64_t)mdeg * 1000000ll;
}

static void ResetTemperatures(struct sp_ctx *ctx, int cold_boot)
{
    uint32_t i;
    const struct sp_model_params *p = ctx->p;

    for (i = 0; i < p->speaker_count; i++) {
        const struct sp_speaker_params *s = &p->spk[i];
        struct sp_speaker_state *st = &ctx->s[i];
        int64_t amb = MdegToNdeg(p->t_ambient_mdeg);
        int64_t coil = cold_boot ? MdegToNdeg(s->t_limit_mdeg - p->t_window_mdeg - 1000)
                                 : MdegToNdeg(s->t_limit_mdeg);
        int64_t rise = coil - amb;
        st->t_coil_ndeg = coil;
        st->t_magnet_ndeg = amb + rise * s->tr_magnet_mdeg_per_w /
                                      (s->tr_magnet_mdeg_per_w + s->tr_coil_mdeg_per_w);
        st->t_coil_hyst_ndeg = st->t_coil_ndeg;
        st->t_magnet_hyst_ndeg = st->t_magnet_ndeg;
        st->gain_cdb = 0;
    }
}

static void Latch(struct sp_ctx *ctx, enum sp_fault fault)
{
    if (ctx->fault == SP_FAULT_NONE)
        ctx->fault = fault;
    ctx->state = SP_STATE_FAULT;
    ctx->lock_reason = SP_LOCK_FAULT;
}

static void Evaluate(struct sp_ctx *ctx, uint64_t now)
{
    uint64_t timeout;

    if (ctx->fault != SP_FAULT_NONE || !ctx->p) {
        ctx->state = SP_STATE_FAULT;
        ctx->lock_reason = SP_LOCK_FAULT;
        return;
    }
    timeout = (uint64_t)ctx->p->lock_timeout_ms * SP_TICKS_PER_MS;
    if (!ctx->sense_running || ctx->last_block_ticks == 0) {
        ctx->state = SP_STATE_LOCKED;
        ctx->lock_reason = ctx->model_initialised ? SP_LOCK_NO_SENSE : SP_LOCK_NOT_STARTED;
        return;
    }
    if (ctx->playback_active && (now < ctx->last_block_ticks ||
                                 now - ctx->last_block_ticks > timeout)) {
        ctx->state = SP_STATE_LOCKED;
        ctx->lock_reason = SP_LOCK_TIMEOUT;
        /* The model missed an unknown amount of heating: restart worst case. */
        ctx->model_stale = 1;
        return;
    }
    if (ctx->model_stale) {
        ctx->state = SP_STATE_LOCKED;
        ctx->lock_reason = SP_LOCK_TIMEOUT;
        return;
    }
    ctx->state = SP_STATE_PROTECTED;
    ctx->lock_reason = SP_LOCK_NONE;
}

enum sp_state SpInit(struct sp_ctx *ctx, const struct sp_model_params *p, int cold_boot)
{
    uint32_t i;

    if (!ctx)
        return SP_STATE_FAULT;
    {
        unsigned char *b = (unsigned char *)ctx;
        for (i = 0; i < sizeof(*ctx); i++)
            b[i] = 0;
    }
    ctx->p = p;
    ctx->state = SP_STATE_LOCKED;
    ctx->lock_reason = SP_LOCK_NOT_STARTED;
    if (!ParamsValid(p)) {
        ctx->p = NULL; /* state is latched; no entry point dereferences p in FAULT */
        Latch(ctx, SP_FAULT_BAD_PARAMS);
        return ctx->state;
    }
    ComputeAlphas(ctx, p->sample_rate);
    ResetTemperatures(ctx, cold_boot);
    ctx->model_initialised = 1;
    ctx->group_gain_cdb = 0;
    return ctx->state;
}

void SpPlayback(struct sp_ctx *ctx, int active, uint64_t now_ticks)
{
    if (!ctx)
        return;
    if (!active && ctx->playback_active)
        ctx->play_end_ticks = now_ticks;
    ctx->playback_active = active ? 1 : 0;
    if (active && ctx->last_block_ticks)
        ctx->last_block_ticks = now_ticks; /* timeout starts with playback, as in Asahi */
    Evaluate(ctx, now_ticks);
}

void SpSense(struct sp_ctx *ctx, int running, uint64_t now_ticks)
{
    if (!ctx)
        return;
    ctx->sense_running = running ? 1 : 0;
    if (!running)
        ctx->last_block_ticks = 0;
    Evaluate(ctx, now_ticks);
}

/* floor(mag * alpha / 2^32) without overflow: mag < 2^63, alpha_q32 < 2^32 (alpha < 1).
 * mag = hi * 2^32 + lo -> hi * alpha + floor(lo * alpha / 2^32), exact; hi * alpha < 2^63 because
 * |delta| is clamped to SP_DELTA_CLAMP (< 2^42), so hi < 2^10. */
static int64_t MulQ32(uint64_t mag, uint64_t alpha_q32)
{
    uint64_t hi = mag >> 32, lo = mag & 0xffffffffull;

    return (int64_t)(hi * alpha_q32 + ((lo * alpha_q32) >> 32));
}

static int64_t Step(int64_t t, int64_t target, const uint64_t alpha_q32[2])
{
    int64_t delta = target - t;

    if (delta > SP_DELTA_CLAMP)
        delta = SP_DELTA_CLAMP;
    if (delta < -SP_DELTA_CLAMP)
        delta = -SP_DELTA_CLAMP;
    /* Conservative rounding (cross-review finding 2: the old int64 product overflowed for
     * |delta| > ~53.7 degC at the gap alpha): heating = ceil(alpha), floor + 1 ndeg; cooling =
     * floor(alpha), floor (less cooling than exact) - re-review N2. */
    if (delta > 0)
        return t + MulQ32((uint64_t)delta, alpha_q32[1]) + 1;
    if (delta < 0)
        return t - MulQ32((uint64_t)(-delta), alpha_q32[0]);
    return t;
}

static void Cool(struct sp_ctx *ctx, uint64_t gap_ticks)
{
    uint64_t steps = gap_ticks / (SP_GAP_STEP_MS * SP_TICKS_PER_MS);
    uint32_t i;
    uint64_t n;

    if (steps > SP_MAX_GAP_STEPS)
        steps = SP_MAX_GAP_STEPS; /* less cooling than real: conservative */
    for (i = 0; i < ctx->p->speaker_count; i++) {
        struct sp_speaker_state *st = &ctx->s[i];
        int64_t amb = MdegToNdeg(ctx->p->t_ambient_mdeg);
        for (n = 0; n < steps; n++) {
            /* Backward-Euler step with zero power: coil -> magnet, magnet -> ambient.
             * Backward Euler decays slower than the exact solution (conservative). */
            int64_t coil = Step(st->t_coil_ndeg, st->t_magnet_ndeg, ctx->gap_alpha_coil_q32[i]);
            int64_t mag = Step(st->t_magnet_ndeg, amb, ctx->gap_alpha_magnet_q32[i]);
            st->t_coil_ndeg = coil;
            st->t_magnet_ndeg = mag;
        }
    }
}

static int64_t Min64(int64_t a, int64_t b) { return a < b ? a : b; }
static int64_t Max64(int64_t a, int64_t b) { return a > b ? a : b; }

int32_t SpProcessBlock(struct sp_ctx *ctx, const int16_t *frames, uint32_t nframes,
                       uint32_t sample_rate, uint64_t now_ticks)
{
    const struct sp_model_params *p;
    uint32_t i, f;
    int32_t group = 0;

    if (!ctx || ctx->state == SP_STATE_FAULT || !ctx->model_initialised)
        return -10000;
    p = ctx->p;
    if (!frames || nframes == 0 || nframes > SP_MAX_BLOCK_FRAMES) {
        Latch(ctx, SP_FAULT_BAD_BLOCK);
        return -10000;
    }
    if (sample_rate < 8000u || sample_rate > 192000u) {
        Latch(ctx, SP_FAULT_BAD_RATE);
        return -10000;
    }
    if (!ctx->sense_running) {
        Evaluate(ctx, now_ticks);
        return -10000;
    }
    if (ctx->model_stale) {
        ResetTemperatures(ctx, 0); /* worst case after a missed interval */
        ctx->model_stale = 0;
    }
    ComputeAlphas(ctx, sample_rate);

    /* Gap cooling only for the idle part of a gap.  Deviation from speakersafetyd
     * (conservative): there the sense stream exists only while playing, so a gap is idle time;
     * here the sense capture runs whenever the link is up, and the part of a gap with playback
     * in it is lost data (no cooling credit; its heating is bounded by the lock timeout). */
    if (ctx->last_block_ticks && !ctx->playback_active) {
        uint64_t from = ctx->play_end_ticks > ctx->last_block_ticks ? ctx->play_end_ticks : ctx->last_block_ticks;
        uint64_t pt = (uint64_t)nframes * SP_TICKS_PER_SEC / sample_rate;
        if (now_ticks > from && now_ticks - from > 4u * pt)
            Cool(ctx, now_ticks - from - pt);
    }

    for (i = 0; i < p->speaker_count; i++) {
        const struct sp_speaker_params *s = &p->spk[i];
        struct sp_speaker_state *st = &ctx->s[i];
        int64_t amb = MdegToNdeg(p->t_ambient_mdeg);
        int64_t hard = MdegToNdeg(s->t_limit_mdeg + s->t_headroom_mdeg);
        int64_t lo = MdegToNdeg(s->t_limit_mdeg - p->t_window_mdeg);
        int64_t win = MdegToNdeg(p->t_window_mdeg);
        int64_t hyst = MdegToNdeg(p->t_hysteresis_mdeg);
        int64_t pwr_sum = 0, temp, num;
        int64_t scale = (int64_t)s->vs_scale_milli * (int64_t)s->is_scale_milli;

        for (f = 0; f < nframes; f++) {
            const int16_t *fr = frames + (size_t)f * p->channels;
            int64_t p_uw = ((int64_t)fr[s->vs_chan] * (int64_t)fr[s->is_chan] * scale) >> 30;
            int64_t coil_t = st->t_magnet_ndeg + p_uw * s->tr_coil_mdeg_per_w;
            int64_t mag_t = amb + p_uw * s->tr_magnet_mdeg_per_w;

            st->t_coil_ndeg = Step(st->t_coil_ndeg, coil_t, ctx->alpha_coil_q32[i]);
            st->t_magnet_ndeg = Step(st->t_magnet_ndeg, mag_t, ctx->alpha_magnet_q32[i]);
            if (st->t_coil_ndeg > hard) {
                Latch(ctx, SP_FAULT_COIL_OVERTEMP);
                return -10000;
            }
            if (st->t_magnet_ndeg > hard) {
                Latch(ctx, SP_FAULT_MAGNET_OVERTEMP);
                return -10000;
            }
            pwr_sum += p_uw;
        }
        if (pwr_sum / (int64_t)nframes < SP_NEG_POWER_LIMIT_UW) {
            Latch(ctx, SP_FAULT_NEGATIVE_POWER);
            return -10000;
        }

        st->t_coil_hyst_ndeg = Min64(Max64(st->t_coil_hyst_ndeg, st->t_coil_ndeg), st->t_coil_ndeg + hyst);
        st->t_magnet_hyst_ndeg =
            Min64(Max64(st->t_magnet_hyst_ndeg, st->t_magnet_ndeg), st->t_magnet_ndeg + hyst);
        temp = Max64(st->t_coil_hyst_ndeg, st->t_magnet_hyst_ndeg);
        num = temp - lo;
        if (num <= 0) {
            st->gain_cdb = 0;
        } else {
            /* gain = min_gain * num / window, magnitude rounded up. */
            int64_t mag = ((int64_t)(-p->min_gain_cdb) * num + win - 1) / win;
            if (mag > 10000)
                mag = 10000;
            st->gain_cdb = mag < 1 ? 0 : (int32_t)-mag;
        }
        if (st->gain_cdb < group)
            group = st->gain_cdb;
    }

    ctx->group_gain_cdb = group;
    ctx->last_block_ticks = now_ticks ? now_ticks : 1u;
    Evaluate(ctx, now_ticks);
    return group;
}

void SpTick(struct sp_ctx *ctx, uint64_t now_ticks)
{
    if (ctx)
        Evaluate(ctx, now_ticks);
}

void SpDoubt(struct sp_ctx *ctx, uint64_t now_ticks)
{
    if (!ctx || ctx->state == SP_STATE_FAULT)
        return;
    ctx->model_stale = 1;
    Evaluate(ctx, now_ticks);
}

void SpImplausible(struct sp_ctx *ctx)
{
    if (ctx)
        Latch(ctx, SP_FAULT_IMPLAUSIBLE);
}

void SpAmpFault(struct sp_ctx *ctx)
{
    if (ctx)
        Latch(ctx, SP_FAULT_AMP_LATCHED);
}

uint32_t SpAmpDvcReg(const struct sp_ctx *ctx, const struct aa_amp_ops *amp, int32_t user_gain_cdb)
{
    uint32_t user, limit;

    if (!ctx || !amp || !amp->dvc_reg_for_cdb)
        return 0xffffffffu;
    if (user_gain_cdb <= SP_LOCK_GAIN_CDB)
        return amp->dvc_lock_floor; /* the floor is always allowed */
    if (ctx->state == SP_STATE_FAULT)
        return 0xffffffffu;
    if (ctx->state != SP_STATE_PROTECTED)
        return amp->dvc_lock_floor;
    user = amp->dvc_reg_for_cdb(user_gain_cdb);
    limit = amp->dvc_reg_for_cdb(ctx->group_gain_cdb);
    return user > limit ? user : limit;
}
