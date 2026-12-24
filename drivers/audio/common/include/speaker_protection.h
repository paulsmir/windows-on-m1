/*
 * Speaker protection: thermal model + fail-closed volume interlock.
 * Model parameters per machine come from the generated machine table.
 *
 * Behavioural equivalent of the Asahi pair "macaudio volume lock (kernel)" +
 * "speakersafetyd (user space)", re-implemented in integer arithmetic so that
 * it runs inside the Windows kernel driver that owns the amplifiers.  The
 * equations are documented in docs/drivers/audio/DESIGN.md section 4; no code
 * was copied (speakersafetyd is GPL-2.0-only after 2.0.2).  Per-machine parameter
 * values and their sources (upstream commit, file, licence, permission) are in
 * the generated machine table comment and drivers/audio/THIRD_PARTY_NOTICES.md.
 *
 * Units: temperatures in nano-degrees Celsius (int64), power in microwatts,
 * gains in hundredths of a dB (centi-dB, <= 0), time in 100 ns ticks.
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SP_MAX_SPEAKERS 2u
#define SP_NDEG_PER_DEG 1000000000ll
#define SP_LOCK_GAIN_CDB (-10000) /* user level that SpAmpDvcReg maps to the lock floor in every state */

/* Per-model parameters.  Temperatures in milli-degC, scales in milli-units,
 * time constants in milliseconds, impedance in milli-ohms. */
struct sp_speaker_params {
    int32_t tr_coil_mdeg_per_w;    /* thermal resistance coil, mK/W */
    int32_t tr_magnet_mdeg_per_w;  /* thermal resistance magnet, mK/W */
    int32_t tau_coil_ms;
    int32_t tau_magnet_ms;
    int32_t t_limit_mdeg;
    int32_t t_headroom_mdeg;
    int32_t z_nominal_mohm;
    int32_t is_scale_milli;        /* full-scale current, mA */
    int32_t vs_scale_milli;        /* full-scale voltage, mV */
    uint8_t is_chan;
    uint8_t vs_chan;
};

struct sp_model_params {
    uint32_t contract_version;
    uint32_t speaker_count;
    uint32_t channels;             /* interleaved int16 sense channels */
    uint32_t sample_rate;          /* sense rate the alphas were derived for */
    int32_t t_ambient_mdeg;
    int32_t t_hysteresis_mdeg;
    int32_t t_window_mdeg;
    uint32_t amp_gain_step;        /* amp gain register value the driver programs */
    uint32_t amp_gain_cap_step;    /* machine cap for that register */
    int32_t min_gain_cdb;          /* 10*log10(max_pwr/peak_pwr), from the generator */
    uint32_t lock_timeout_ms;      /* sense/model watchdog while playing; + the driver timer <= 250 ms */
    struct sp_speaker_params spk[SP_MAX_SPEAKERS];
};

uint32_t SpParamsChecksum(const struct sp_model_params *p);

enum sp_state {
    SP_STATE_LOCKED = 0,    /* volume pinned at the -100 dB lock floor */
    SP_STATE_PROTECTED = 1, /* volume <= thermal limit, model live */
    SP_STATE_FAULT = 2      /* amps shut down, latched until device restart */
};

enum sp_fault {
    SP_FAULT_NONE = 0,
    SP_FAULT_BAD_PARAMS = 1,
    SP_FAULT_COIL_OVERTEMP = 2,
    SP_FAULT_MAGNET_OVERTEMP = 3,
    SP_FAULT_NEGATIVE_POWER = 4,
    SP_FAULT_BAD_RATE = 5,
    SP_FAULT_AMP_LATCHED = 6,
    SP_FAULT_BAD_BLOCK = 7,
    SP_FAULT_IMPLAUSIBLE = 8 /* the V/I data repeatedly contradict what the amps were told to play */
};

enum sp_lock_reason {
    SP_LOCK_NONE = 0,
    SP_LOCK_NOT_STARTED = 1,
    SP_LOCK_NO_SENSE = 2,
    SP_LOCK_TIMEOUT = 3,
    SP_LOCK_FAULT = 4
};

struct sp_speaker_state {
    int64_t t_coil_ndeg;
    int64_t t_magnet_ndeg;
    int64_t t_coil_hyst_ndeg;
    int64_t t_magnet_hyst_ndeg;
    int32_t gain_cdb;
};

struct sp_ctx {
    const struct sp_model_params *p;
    struct sp_speaker_state s[SP_MAX_SPEAKERS];
    /* Q32 step factors, each as [0] floor (used when the step cools) and [1] ceiling (used when
     * it heats): every rounding goes toward the hotter, more attenuating side (re-review N2). */
    uint64_t alpha_coil_q32[SP_MAX_SPEAKERS][2];
    uint64_t alpha_magnet_q32[SP_MAX_SPEAKERS][2];
    uint64_t gap_alpha_coil_q32[SP_MAX_SPEAKERS][2];   /* 100 ms cooling step */
    uint64_t gap_alpha_magnet_q32[SP_MAX_SPEAKERS][2];
    enum sp_state state;
    enum sp_fault fault;
    enum sp_lock_reason lock_reason;
    int playback_active;
    int sense_running;
    int model_initialised;
    int model_stale;           /* sense gap while playing: restart worst case */
    uint64_t play_end_ticks;   /* when playback last stopped: gap cooling counts only after it */
    uint64_t last_block_ticks;
    int32_t group_gain_cdb;
};

/*
 * Initialise.  cold_boot != 0 only when the driver can prove this is the
 * first start in this boot session (volatile registry marker absent): then
 * the coil starts at t_limit - t_window - 1 degC; otherwise at t_limit
 * (worst case: the speaker may have been driven hard just before a driver
 * restart).  Returns SP_STATE_LOCKED, or SP_STATE_FAULT on bad parameters.
 */
enum sp_state SpInit(struct sp_ctx *ctx, const struct sp_model_params *p, int cold_boot);

/* Speaker playback stream started/stopped (render pin of the speaker circuit). */
void SpPlayback(struct sp_ctx *ctx, int active, uint64_t now_ticks);
/* Sense capture stream started/stopped. */
void SpSense(struct sp_ctx *ctx, int running, uint64_t now_ticks);

/*
 * Feed one block of interleaved int16 V/I sense frames captured at
 * sample_rate.  Updates the thermal model, applies cooling for gaps longer
 * than four blocks, and returns the group gain limit in centi-dB (<= 0).
 * Any invariant violation latches SP_STATE_FAULT.
 */
int32_t SpProcessBlock(struct sp_ctx *ctx, const int16_t *frames, uint32_t nframes,
                       uint32_t sample_rate, uint64_t now_ticks);

/* Periodic watchdog (driver timer, independent of the sense path). */
void SpTick(struct sp_ctx *ctx, uint64_t now_ticks);
/* Something about the sense data is in doubt (a hole, a wrong time, an implausible block): LOCKED now, and the next
 * block restarts the temperatures from the worst case.  Never unlocks anything; no effect in FAULT. */
void SpDoubt(struct sp_ctx *ctx, uint64_t now_ticks);
/* The doubt keeps coming back: latched FAULT. */
void SpImplausible(struct sp_ctx *ctx);
/* Amplifier latched OCE/OTE/brownout or I2C failure on the amp path. */
void SpAmpFault(struct sp_ctx *ctx);

/*
 * The only value the driver may program into TAS2770 PLAY_CFG2 (digital
 * volume) through the amplifier backend: max(user attenuation, protection
 * limit), the backend's lock floor when LOCKED or when asked for SP_LOCK_GAIN_CDB
 * (in every state, FAULT included: the I2C fallback when an SDZ drop failed).
 * Returns 0xffffffff for any other request in FAULT: the caller must keep the
 * amplifiers in shutdown (PWR_CTRL=SHUTDOWN, SDZ low).
 */
struct aa_amp_ops;
uint32_t SpAmpDvcReg(const struct sp_ctx *ctx, const struct aa_amp_ops *amp, int32_t user_gain_cdb);

#ifdef __cplusplus
}
#endif
