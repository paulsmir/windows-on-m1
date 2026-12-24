/*
 * Part backends: CS42L83 headphone codec, TAS2770-family amplifier.
 * Facts and their sources: docs/drivers/audio/DESIGN.md section 2.
 */
#include "apple_audio_codecs.h"
#include "apple_audio_machine.h"

/*
 * CS42L42/CS42L83 datasheet table 4-5 operating points.  Rows for the
 * 64-BCLK Apple codec link are kept: the MCA drives BCLK = 64 * Fs
 * (2 slots x 32 bit), so SCLK is 2.8224 MHz at 44.1 kHz, 3.072 MHz at 48 kHz,
 * 5.6448 MHz at 88.2 kHz and 6.144 MHz at 96 kHz.
 */
static const struct cs42l83_pll_row g_rows[] = {
    {2822400u, 1u, 0x00u, 0x40u, 0x000000u, 0x03u, 0x10u, 11289600u, 128u, 1u},
    {3072000u, 1u, 0x00u, 0x3eu, 0x800000u, 0x03u, 0x10u, 12000000u, 125u, 1u},
    {5644800u, 1u, 0x01u, 0x40u, 0x000000u, 0x03u, 0x10u, 11289600u, 128u, 1u},
    {6144000u, 1u, 0x01u, 0x3eu, 0x800000u, 0x03u, 0x10u, 12000000u, 125u, 1u},
    {6144000u, 1u, 0x01u, 0x40u, 0x000000u, 0x03u, 0x10u, 12288000u, 128u, 1u},
};

const struct cs42l83_pll_row *Cs42l83FindPllRow(uint32_t sclk_hz, uint32_t sample_rate)
{
    size_t i;

    if (sample_rate == 0)
        return NULL;
    for (i = 0; i < sizeof(g_rows) / sizeof(g_rows[0]); i++) {
        if (g_rows[i].mclk_int_hz % sample_rate)
            continue;
        if (g_rows[i].sclk_hz == sclk_hz)
            return &g_rows[i];
    }
    return NULL;
}

static int Push(struct aa_plan *plan, uint8_t kind, uint32_t reg, uint32_t mask, uint32_t value)
{
    struct aa_op *op;

    if (plan->count >= AA_PLAN_MAX_OPS)
        return -1;
    op = &plan->ops[plan->count++];
    op->kind = kind;
    op->block = kind == AA_OP_DELAY_US ? 0 : AA_BLOCK_CODEC;
    op->unit = 0;
    op->reserved = 0;
    op->offset = reg;
    op->mask = mask;
    op->value = value;
    return 0;
}

#define C_W(reg, val) Push(plan, AA_OP_WRITE, (reg), 0xffu, (val))
#define C_M(reg, msk, val) Push(plan, AA_OP_MODIFY, (reg), (msk), (val))
#define C_POLL(reg, msk, us) Push(plan, AA_OP_POLL_SET, (reg), (msk), (us))
#define C_DELAY(us) Push(plan, AA_OP_DELAY_US, 0, 0, (us))

int Cs42l83PlanInit(struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_PWR_CTL1, 0xfdu, 0xfcu);
    r |= C_M(CS42L83_ASP_CLK_CFG, 0x1fu, 0x03u);
    r |= C_M(CS42L83_ASP_FRM_CFG, 0x1fu, 0x0au);
    r |= C_M(CS42L83_HP_CTL, CS42L83_HP_CTL_MUTE_AB, CS42L83_HP_CTL_MUTE_AB);
    return r ? -1 : 0;
}

int Cs42l83PlanPlaybackConfigure(uint32_t sclk_hz, uint32_t sample_rate, uint32_t channels,
                                 uint32_t sample_bytes, struct aa_plan *plan)
{
    const struct cs42l83_pll_row *row;
    uint32_t width, fsync, internal_fs, asrc;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (channels < 1 || channels > 2 || sample_bytes < 2 || sample_bytes > 4)
        return -1;
    row = Cs42l83FindPllRow(sclk_hz, sample_rate);
    if (!row)
        return -1;
    fsync = sclk_hz / sample_rate;
    if (fsync * sample_rate != sclk_hz || (fsync % 2u) != 0 || fsync < 2u || fsync > 0x10000u)
        return -1;
    width = sample_bytes - 1u;

    /* ASP RX: channel 1 on low LRCLK, channel 2 on high LRCLK, both enabled. */
    r |= C_M(CS42L83_ASP_RX_DAI0_CH1_AP_RES, 0x43u, width);
    r |= C_M(CS42L83_ASP_RX_DAI0_CH2_AP_RES, 0x43u, width | 0x40u);
    r |= C_M(CS42L83_SP_RX_CH_SEL, 0x0cu, (channels - 1u) << 2);
    r |= C_M(CS42L83_ASP_RX_DAI0_EN, 0x3cu, 0x0cu);

    /* PLL operating point. */
    internal_fs = (row->mclk_int_hz != 12000000u && row->mclk_int_hz != 24000000u) ? 1u : 0u;
    r |= C_M(CS42L83_MCLK_CTL, CS42L83_MCLK_CTL_INTERNAL_FS, internal_fs << 1);
    if (!row->mclk_src_sel) {
        r |= C_M(CS42L83_PLL_CTL1, 0x01u, 0);
    } else {
        r |= C_M(CS42L83_PLL_DIV_CFG1, 0x03u, row->sclk_prediv);
        r |= C_M(CS42L83_PLL_DIV_INT, 0xffu, row->pll_div_int);
        r |= C_M(CS42L83_PLL_DIV_FRAC0, 0xffu, row->pll_div_frac & 0xffu);
        r |= C_M(CS42L83_PLL_DIV_FRAC1, 0xffu, (row->pll_div_frac >> 8) & 0xffu);
        r |= C_M(CS42L83_PLL_DIV_FRAC2, 0xffu, (row->pll_div_frac >> 16) & 0xffu);
        r |= C_M(CS42L83_PLL_CTL4, 0x03u, row->pll_mode);
        r |= C_M(CS42L83_PLL_CTL3, 0xffu, (uint32_t)row->pll_divout * row->n);
        r |= C_M(CS42L83_PLL_CAL_RATIO, 0xffu, row->pll_cal_ratio);
    }

    /* LRCLK period and 50 % pulse width. */
    r |= C_M(CS42L83_FSYNC_P_LOWER, 0xffu, (fsync - 1u) & 0xffu);
    r |= C_M(CS42L83_FSYNC_P_UPPER, 0xffu, ((fsync - 1u) >> 8) & 0xffu);
    r |= C_M(CS42L83_FSYNC_PW_LOWER, 0xffu, (fsync / 2u - 1u) & 0xffu);
    r |= C_M(CS42L83_FSYNC_PW_UPPER, 0xffu, ((fsync / 2u - 1u) >> 8) & 0xffu);

    /* ASRCs: 96k-capable, MCLK nearest 125 * Fs. */
    asrc = sample_rate <= 48000u ? 0u : 1u;
    r |= C_M(CS42L83_FS_RATE_EN, 0x0fu, 0x03u);
    r |= C_M(CS42L83_IN_ASRC_CLK, 0x01u, asrc);
    r |= C_M(CS42L83_OUT_ASRC_CLK, 0x01u, asrc);
    return r ? -1 : 0;
}

int Cs42l83PlanPlaybackUnmute(const struct cs42l83_pll_row *row, struct aa_plan *plan)
{
    int r = 0;

    if (!plan || !row)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_ASP_CLK_CFG, CS42L83_ASP_SCLK_EN, CS42L83_ASP_SCLK_EN);
    r |= C_M(CS42L83_PWR_CTL1, CS42L83_PWR_PLAYBACK, 0);
    r |= C_DELAY(CS42L83_HP_ADC_EN_TIME_US);
    if (row->mclk_src_sel) {
        r |= C_M(CS42L83_PLL_CTL1, 0x01u, 0x01u);
        if (row->n > 1u) {
            r |= C_DELAY(CS42L83_PLL_DIVOUT_TIME_US);
            r |= C_M(CS42L83_PLL_CTL3, 0xffu, row->pll_divout);
        }
        r |= C_POLL(CS42L83_PLL_LOCK_STATUS, 0x01u, CS42L83_PLL_LOCK_TIMEOUT_US);
        r |= C_M(CS42L83_MCLK_SRC_SEL, CS42L83_MCLK_SRC_SEL_PLL, CS42L83_MCLK_SRC_SEL_PLL);
    }
    r |= C_W(CS42L83_OSC_SWITCH, CS42L83_OSC_SWITCH_SCLK_PRESENT);
    r |= C_DELAY(CS42L83_CLOCK_SWITCH_DELAY_US);
    r |= C_M(CS42L83_HP_CTL, CS42L83_HP_CTL_MUTE_AB, 0);
    return r ? -1 : 0;
}

int Cs42l83PlanPlaybackMute(struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_HP_CTL, CS42L83_HP_CTL_MUTE_AB, CS42L83_HP_CTL_MUTE_AB);
    r |= C_W(CS42L83_OSC_SWITCH, 0);
    r |= C_DELAY(CS42L83_CLOCK_SWITCH_DELAY_US);
    r |= C_M(CS42L83_MCLK_SRC_SEL, CS42L83_MCLK_SRC_SEL_PLL, 0);
    r |= C_DELAY(200u);
    r |= C_M(CS42L83_PLL_CTL1, 0x01u, 0);
    r |= C_M(CS42L83_PWR_CTL1, CS42L83_PWR_PLAYBACK, CS42L83_PWR_PLAYBACK);
    r |= C_M(CS42L83_ASP_CLK_CFG, CS42L83_ASP_SCLK_EN, 0);
    return r ? -1 : 0;
}

/* A ramp step costs 3 ops (two channel writes + delay), the last one 2: this many
 * steps always fit one plan, so the full -63..0 dB range is always buildable. */
#define CS42L83_RAMP_MAX_STEPS ((AA_PLAN_MAX_OPS + 1u) / 3u)
typedef char cs42l83_ramp_fits_full_range[(CS42L83_RAMP_MAX_STEPS * 4u >= 63u) ? 1 : -1];

int Cs42l83PlanMixerRamp(int32_t from_db, int32_t to_db, uint32_t step_db, uint32_t step_us, struct aa_plan *plan)
{
    int32_t db, span;
    uint32_t min_step;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (from_db > 0 || to_db > 0 || step_db == 0 || step_db > 63u)
        return -1;
    if (from_db < CS42L83_MIXER_MUTE_DB)
        from_db = CS42L83_MIXER_MUTE_DB;
    if (to_db < CS42L83_MIXER_MUTE_DB)
        to_db = CS42L83_MIXER_MUTE_DB;
    /* Widen the step only as far as needed to fit one plan (never a truncated ramp). */
    span = from_db > to_db ? from_db - to_db : to_db - from_db;
    min_step = ((uint32_t)span + CS42L83_RAMP_MAX_STEPS - 1u) / CS42L83_RAMP_MAX_STEPS;
    if (step_db < min_step)
        step_db = min_step;
    db = from_db;
    for (;;) {
        if (db < to_db)
            db = (to_db - db > (int32_t)step_db) ? db + (int32_t)step_db : to_db;
        else if (db > to_db)
            db = (db - to_db > (int32_t)step_db) ? db - (int32_t)step_db : to_db;
        r |= C_W(CS42L83_MIXER_CHA_VOL, Cs42l83MixerVolumeReg(db));
        r |= C_W(CS42L83_MIXER_CHB_VOL, Cs42l83MixerVolumeReg(db));
        if (r || db == to_db)
            break;
        r |= C_DELAY(step_us);
    }
    return r ? -1 : 0;
}

uint32_t Cs42l83MixerVolumeReg(int32_t gain_db)
{
    if (gain_db >= 0)
        return 0;
    if (gain_db <= -63)
        return 0x3fu;
    return (uint32_t)(-gain_db);
}

uint32_t Tas2770DvcRegForCentiDb(int32_t gain_cdb)
{
    uint32_t steps;

    if (gain_cdb >= 0)
        return 0;
    if (gain_cdb <= -10000)
        return TAS2770_DVC_LOCK_FLOOR;
    steps = (uint32_t)((-gain_cdb + 49) / 50); /* ceil: more attenuation */
    return steps > TAS2770_DVC_LOCK_FLOOR ? TAS2770_DVC_LOCK_FLOOR : steps;
}

static int32_t Tas2770CentiDbForDvc(uint32_t reg)
{
    return reg > TAS2770_DVC_MAX_ATTEN ? -10050 : -(int32_t)(reg * 50u);
}

/* 11 dBV + 0.5 dB per step (Linux tas2770_digital_tlv), 1000 x 10^((11 + step / 2) / 20) */
static uint32_t Tas2770FullScaleMv(uint32_t gain_step)
{
    static const uint16_t mv[] = {3548, 3758, 3981, 4217, 4467, 4732, 5012, 5309, 5623, 5957, 6310,
                                  6683, 7079, 7499, 7943, 8414, 8913, 9441, 10000, 10593, 11220};
    return gain_step < sizeof(mv) / sizeof(mv[0]) ? mv[gain_step] : 0u;
}

uint32_t Tas2770AmpGainReg(uint32_t requested_step, uint32_t cap_step)
{
    uint32_t cap = cap_step < TAS2770_AMP_GAIN_MAX_STEP ? cap_step : TAS2770_AMP_GAIN_MAX_STEP;
    return requested_step > cap ? cap : requested_step;
}

int Cs42l83PlanPlaybackUnmuteForClock(uint32_t sclk_hz, uint32_t sample_rate, struct aa_plan *plan)
{
    const struct cs42l83_pll_row *row = Cs42l83FindPllRow(sclk_hz, sample_rate);

    if (!plan)
        return -1;
    plan->count = 0;
    return row ? Cs42l83PlanPlaybackUnmute(row, plan) : -1;
}

uint32_t Cs42l83DeviceId(uint8_t ab, uint8_t cd, uint8_t e)
{
    return ((uint32_t)ab << 12) | ((uint32_t)cd << 4) | ((uint32_t)e >> 4);
}

/* ------------------------------------------------------ TAS2770 plans -- */

static int AmpPush(struct aa_plan *plan, uint8_t amp, uint8_t kind, uint32_t reg, uint32_t mask, uint32_t value)
{
    struct aa_op *op;

    if (plan->count >= AA_PLAN_MAX_OPS)
        return -1;
    op = &plan->ops[plan->count++];
    op->kind = kind;
    op->block = kind == AA_OP_DELAY_US ? 0 : AA_BLOCK_AMP;
    op->unit = amp;
    op->reserved = 0;
    op->offset = reg;
    op->mask = mask;
    op->value = value;
    return 0;
}

int Tas2770PlanInit(const struct aa_amp_cfg *cfg, uint8_t amp, struct aa_plan *plan)
{
    uint32_t rate_bits;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!cfg || cfg->rx_slot > 15u || cfg->vsense_slot > 63u || cfg->isense_slot > 63u ||
        cfg->vsense_slot == cfg->isense_slot)
        return -1;
    switch (cfg->sample_rate) {
    case 48000: rate_bits = 0x06u; break; /* SMP 48k family, 44.1/48 ramp */
    case 44100: rate_bits = 0x26u; break;
    default: return -1;
    }
    /* F6: SDZ was just raised: the part needs 1-2 ms before the first transfer (Linux tas2770). */
    r |= AmpPush(plan, amp, AA_OP_DELAY_US, 0, 0, 2000u);
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PAGE, 0xffu, 0);
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_BOOK, 0xffu, 0);
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_SW_RST, 0xffu, 0x01u);
    r |= AmpPush(plan, amp, AA_OP_DELAY_US, 0, 0, 2000u);
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PAGE, 0xffu, 0);
    /* Whole bytes where the reset default is known (D8 / F4; Linux tas2770 reg_defaults): PWR_CTRL
     * 0x0e -> 0x02 = shutdown with V/I sense powered (sense power changes need a trip through
     * shutdown); PLAY_CFG0 0x10 -> the capped gain (bits 7:5 stay 0). */
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PWR_CTRL, 0xffu, TAS2770_PWR_CTRL_SHUTDOWN);
    /* No digital-volume write here: after the software reset the register is at the part's
     * default; the speaker model writes the floor next (AMP_DVC, value from SpAmpDvcReg, the
     * only writer) and keeps the amp in shutdown until then. */
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PLAY_CFG0, 0xffu,
                 Tas2770AmpGainReg(cfg->gain_step, cfg->gain_cap));
    /* I2S + IB_IF: RX on falling edge, start slot 1; FPOL rising; 32-bit words/slots;
     * ASI1 source = Left; this amp's slot; idle SDOUT driven to zero; sense slots. */
    r |= AmpPush(plan, amp, AA_OP_MODIFY, TAS2770_REG_TDM_CFG0, 0x2fu, rate_bits);
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_TDM_CFG1, 0xffu, 0x03u); /* default 0x02 */
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_TDM_CFG2, 0xffu, 0x1eu); /* default 0x0a */
    r |= AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_TDM_CFG3, 0xffu, ((uint32_t)cfg->rx_slot << 4) | cfg->rx_slot);
    /* DT dai-tdm-idle-mode = "zero" (macaudio.c -> SND_SOC_DAI_TDM_IDLE_ZERO; Linux
     * tas2770_set_dai_tdm_idle): idle SDOUT slots driven to zero = keeper on, fill off. */
    r |= AmpPush(plan, amp, AA_OP_MODIFY, TAS2770_REG_TDM_CFG4, TAS2770_TDM_CFG4_TX_KEEPER | TAS2770_TDM_CFG4_TX_FILL,
                 TAS2770_TDM_CFG4_TX_KEEPER);
    r |= AmpPush(plan, amp, AA_OP_MODIFY, TAS2770_REG_TDM_CFG5, 0x7fu, 0x40u | cfg->vsense_slot);
    r |= AmpPush(plan, amp, AA_OP_MODIFY, TAS2770_REG_TDM_CFG6, 0x7fu, 0x40u | cfg->isense_slot);
    return r ? -1 : 0;
}

int Tas2770PlanMode(uint8_t amp, uint32_t mode, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (mode != TAS2770_PWR_CTRL_ACTIVE && mode != TAS2770_PWR_CTRL_MUTE && mode != TAS2770_PWR_CTRL_SHUTDOWN)
        return -1;
    /* the whole byte: mode in [1:0], V/I sense powered ([3:2] = 0), [7:4] at the default 0 (D8 / F4) */
    return AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PWR_CTRL, 0xffu, mode);
}

int Tas2770PlanDvc(uint8_t amp, uint32_t reg, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (reg > TAS2770_DVC_MAX_ATTEN)
        return -1;
    return AmpPush(plan, amp, AA_OP_WRITE, TAS2770_REG_PLAY_CFG2, 0xffu, reg);
}

int Tas2770LatchedFault(uint8_t lat0, uint8_t lat1)
{
    return (lat0 & TAS2770_LAT0_FAULTS) || (lat1 & TAS2770_LAT1_FAULTS);
}

int Cs42l83PlanJackDetectInit(int ts_inv, struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_MISC_DET_CTL, 0x18u, 0);                 /* DETECT_MODE = 0 */
    r |= C_M(CS42L83_MIC_DET_CTL1, 0xc0u, 0x80u);             /* LATCH_TO_VP 1, EVENT_STAT_SEL 0 */
    r |= C_M(CS42L83_HS_CLAMP_DISABLE, 0x01u, 0x01u);
    r |= C_M(CS42L83_TSENSE_CTL, CS42L83_TSENSE_TS_INV, CS42L83_TSENSE_TS_INV);
    r |= C_M(CS42L83_TIPSENSE_CTL, 0xe3u, (3u << 6) | ((ts_inv ? 0u : 1u) << 5) | 2u);
    return r ? -1 : 0;
}

enum cs42l83_jack Cs42l83JackDecode(uint8_t tsrs_plug_status)
{
    switch ((tsrs_plug_status & (CS42L83_TS_PLUG | CS42L83_TS_UNPLUG)) >> 2) {
    case 3: return CS42L83_JACK_PLUGGED;
    case 0: return CS42L83_JACK_UNPLUGGED;
    default: return CS42L83_JACK_TRANSITION;
    }
}

#define HSDET_CTL2(ctrl) (((ctrl) << 6) | (2u << 4) | (0u << 3) | 3u)

int Cs42l83PlanHsTypeDetectStart(uint32_t ramp_us, uint32_t detect_timeout_us, struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!ramp_us || !detect_timeout_us)
        return -1; /* no unmeasured default */
    r |= C_M(CS42L83_DET_INT2_MASK, 0xc7u, 0xc7u);            /* TF FT HSBIAS_HIZ SHORT_RLS SHORT_DET masked */
    r |= C_M(CS42L83_CODEC_INT_MASK, 0x03u, 0x03u);           /* polled: keep PDN_DONE/AUTO_DONE masked */
    r |= C_M(CS42L83_HS_BIAS_CTL, 0x03u, CS42L83_HSBIAS_RAMP_SLOW);
    r |= C_M(CS42L83_MISC_DET_CTL, 0x07u, (1u << 1) | 1u);    /* HSBIAS grounded, mic level detect off */
    r |= C_M(CS42L83_HSBIAS_SC_AUTOCTL, 0xe7u, 3u);
    r |= C_M(CS42L83_HSDET_CTL2, 0xfbu, HSDET_CTL2(0u));      /* manual, disabled */
    r |= C_M(CS42L83_DAC_CTL2, 0xffu, (8u << 4) | (1u << 2) | (1u << 1) | 1u);
    r |= C_M(CS42L83_MISC_DET_CTL, 0x07u, (3u << 1) | 1u);    /* HSBIAS 2.7 V */
    r |= C_DELAY(ramp_us);
    r |= C_M(CS42L83_HSDET_CTL2, 0xfbu, HSDET_CTL2(3u));      /* automatic, enabled */
    r |= C_POLL(CS42L83_CODEC_STATUS, CS42L83_HSDET_AUTO_DONE, detect_timeout_us);
    return r ? -1 : 0;
}

int Cs42l83PlanHsTypeDetectFinish(struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    return C_M(CS42L83_HSDET_CTL2, 0xfbu, HSDET_CTL2(2u)) ? -1 : 0; /* automatic, disabled */
}

int Cs42l83PlanHsBiasOff(struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    return C_M(CS42L83_MISC_DET_CTL, 0x07u, (1u << 1) | 1u) ? -1 : 0;
}

enum cs42l83_hs_type Cs42l83HsTypeDecode(uint8_t hs_det_status)
{
    return (enum cs42l83_hs_type)(hs_det_status & 0x03u);
}

int Cs42l83HsTypeHasMic(enum cs42l83_hs_type t)
{
    return t == CS42L83_HS_CTIA || t == CS42L83_HS_OMTP;
}

int Cs42l83PlanCaptureFormat(uint32_t sample_bytes, struct aa_plan *plan)
{
    uint32_t w;

    if (!plan)
        return -1;
    plan->count = 0;
    if (sample_bytes < 2 || sample_bytes > 4)
        return -1;
    w = sample_bytes - 1u;
    return C_M(CS42L83_ASP_TX_CH_AP_RES, 0xcfu, 0x40u | (w << 2) | w) ? -1 : 0;
}

int Cs42l83PlanHpMute(int mute, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    return C_M(CS42L83_HP_CTL, CS42L83_HP_CTL_MUTE_AB, mute ? CS42L83_HP_CTL_MUTE_AB : 0) ? -1 : 0;
}

int Cs42l83PlanCaptureConfigure(uint32_t sclk_hz, uint32_t sample_rate, uint32_t sample_bytes, struct aa_plan *plan)
{
    uint32_t i;
    struct aa_plan clk;

    if (!plan)
        return -1;
    plan->count = 0;
    if (sample_bytes < 2 || sample_bytes > 4)
        return -1;
    /* Reuse the playback clock part (PLL, LRCLK, ASRC); drop its ASP RX ops. */
    if (Cs42l83PlanPlaybackConfigure(sclk_hz, sample_rate, 2, sample_bytes, &clk))
        return -1;
    if (Cs42l83PlanCaptureFormat(sample_bytes, plan))
        return -1;
    for (i = 0; i < clk.count; i++) {
        uint32_t off = clk.ops[i].offset;
        if (off == CS42L83_ASP_RX_DAI0_CH1_AP_RES || off == CS42L83_ASP_RX_DAI0_CH2_AP_RES ||
            off == CS42L83_SP_RX_CH_SEL || off == CS42L83_ASP_RX_DAI0_EN)
            continue;
        if (plan->count >= AA_PLAN_MAX_OPS)
            return -1;
        plan->ops[plan->count++] = clk.ops[i];
    }
    return 0;
}

int Cs42l83PlanCapturePowerUp(struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_ASP_CLK_CFG, CS42L83_ASP_SCLK_EN, CS42L83_ASP_SCLK_EN);
    r |= C_M(CS42L83_PWR_CTL1, CS42L83_PWR_CAPTURE, 0);
    r |= C_DELAY(CS42L83_HP_ADC_EN_TIME_US);
    r |= C_M(CS42L83_ASP_TX_SZ_EN, 0x01u, 0x01u);
    r |= C_M(CS42L83_ASP_TX_CH_EN, 0x03u, 0x03u);
    return r ? -1 : 0;
}

int Cs42l83PlanCapturePowerDown(struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    r |= C_M(CS42L83_ASP_TX_CH_EN, 0x03u, 0);
    r |= C_M(CS42L83_ASP_TX_SZ_EN, 0x01u, 0);
    r |= C_M(CS42L83_PWR_CTL1, CS42L83_PWR_CAPTURE, CS42L83_PWR_CAPTURE);
    return r ? -1 : 0;
}

/* ------------------------------------------------------------- backends -- */

static uint32_t Cs42l83Id(uint8_t a, uint8_t b, uint8_t c)
{
    return Cs42l83DeviceId(a, b, c);
}

static int Cs42l83Jack(uint8_t status)
{
    enum cs42l83_jack j = Cs42l83JackDecode(status);
    return j == CS42L83_JACK_PLUGGED ? 1 : (j == CS42L83_JACK_UNPLUGGED ? 0 : -1);
}

static int Cs42l83HsMic(uint8_t status)
{
    return Cs42l83HsTypeHasMic(Cs42l83HsTypeDecode(status));
}

static const struct aa_hp_codec_ops g_cs42l83_ops = {
    CS42L83_CHIP_ID,
    1u,
    CS42L83_REG_PAGE,
    {CS42L83_DEVID_AB, CS42L83_DEVID_CD, CS42L83_DEVID_E},
    {CS42L83_MIXER_CHA_VOL, CS42L83_MIXER_CHB_VOL},
    CS42L83_TSRS_PLUG_STATUS,
    CS42L83_TS_PLUG,
    Cs42l83Id,
    Cs42l83PlanInit,
    Cs42l83PlanPlaybackConfigure,
    Cs42l83PlanPlaybackUnmuteForClock,
    Cs42l83PlanPlaybackMute,
    Cs42l83MixerVolumeReg,
    Cs42l83PlanJackDetectInit,
    Cs42l83Jack,
    CS42L83_HS_DET_STATUS,
    Cs42l83PlanHsTypeDetectStart,
    Cs42l83PlanHsTypeDetectFinish,
    Cs42l83PlanHsBiasOff,
    Cs42l83HsMic,
    Cs42l83PlanHpMute,
    Cs42l83PlanCaptureFormat,
    Cs42l83PlanCapturePowerUp,
    Cs42l83PlanCapturePowerDown,
    Cs42l83PlanMixerRamp,
};

/*
 * The TAS2770 write list for the amp-write gate (SPEAKER_STAGE3.md 4.8 documents the same table).
 * Derived from Tas2770PlanInit / Tas2770PlanMode / Tas2770PlanDvc; the host test proves every op of
 * those plans matches exactly one row and every row is used.
 */
static const struct ag_rule g_tas2770_rules[] = {
    {TAS2770_REG_PAGE, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0, 0},          /* page 0 */
    {TAS2770_REG_BOOK, AA_OP_WRITE, 0xffu, AG_EXACT, 0x00u, 0, 0},          /* book 0 */
    {TAS2770_REG_SW_RST, AA_OP_WRITE, 0xffu, AG_RESET, 0x01u, 0, 0},        /* software reset */
    {TAS2770_REG_PWR_CTRL, AA_OP_WRITE, 0xffu, AG_MODE, 0, 0, 0},           /* ACTIVE/MUTE/SHUTDOWN, V/I sense powered */
    {TAS2770_REG_PLAY_CFG0, AA_OP_WRITE, 0xffu, AG_GAIN, 0, 0, 0},          /* amp gain <= min(limit, machine cap) */
    {TAS2770_REG_PLAY_CFG2, AA_OP_WRITE, 0xffu, AG_DVC, 0, 0, 0},           /* volume >= max(limit, stage ceiling) */
    {TAS2770_REG_TDM_CFG0, AA_OP_MODIFY, 0x2fu, AG_ONE_OF, 0x06u, 0x26u, 0xd0u}, /* 48 / 44.1 kHz frame */
    {TAS2770_REG_TDM_CFG1, AA_OP_WRITE, 0xffu, AG_EXACT, 0x03u, 0, 0},      /* RX edge, start slot (default 0x02) */
    {TAS2770_REG_TDM_CFG2, AA_OP_WRITE, 0xffu, AG_EXACT, 0x1eu, 0, 0},      /* 32-bit words/slots, ASI1 Left (default 0x0a) */
    {TAS2770_REG_TDM_CFG3, AA_OP_WRITE, 0xffu, AG_SLOT_PAIR, 0, 0, 0},      /* this amp's RX slot */
    {TAS2770_REG_TDM_CFG4, AA_OP_MODIFY, TAS2770_TDM_CFG4_TX_KEEPER | TAS2770_TDM_CFG4_TX_FILL, AG_EXACT,
     TAS2770_TDM_CFG4_TX_KEEPER, 0, 0xcfu}, /* idle mode "zero" (DT): keeper on, fill off */
    {TAS2770_REG_TDM_CFG5, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0, 0x80u}, /* V sense slot + enable */
    {TAS2770_REG_TDM_CFG6, AA_OP_MODIFY, 0x7fu, AG_SENSE_SLOT, 0, 0, 0x80u}, /* I sense slot + enable */
};

/* Listed reads: the B3 read-back and the latched-fault registers. */
/* The read list (gate: reads only, refused without a grant and before the power-up delay).  The receipts package
 * after EXP2770 (analysis 5.2) adds, read-only and page 0 (Linux tas2770.h): PLAY_CFG1 0x04, MSC_CFG0 0x07,
 * TDM_CFG7 0x11, BO_PRV0 0x1b, INT_MASK0/1 0x20/0x21, live interrupts 0x22/0x23, VBAT 0x27/0x28, TEMP 0x29/0x2a,
 * INT_CFG 0x30, DIN_PD 0x31, MISC_IRQ 0x32, CLK_CFG 0x3c, TDM_CLK_DETC 0x77, REV 0x7d.  Order = SpkAmpRcpt v2. */
static const uint8_t g_tas2770_reads[] = {
    TAS2770_REG_PAGE,      TAS2770_REG_PWR_CTRL,  TAS2770_REG_PLAY_CFG0, 0x04u,
    TAS2770_REG_PLAY_CFG2, 0x07u,                 TAS2770_REG_TDM_CFG0,  TAS2770_REG_TDM_CFG1,
    TAS2770_REG_TDM_CFG2,  TAS2770_REG_TDM_CFG3,  TAS2770_REG_TDM_CFG4,  TAS2770_REG_TDM_CFG5,
    TAS2770_REG_TDM_CFG6,  0x11u,                 0x1bu,                 0x20u,
    0x21u,                 0x22u,                 0x23u,                 TAS2770_REG_LAT_INT0,
    TAS2770_REG_LAT_INT1,  0x27u,                 0x28u,                 0x29u,
    0x2au,                 0x30u,                 0x31u,                 0x32u,
    0x3cu,                 0x77u,                 0x7du,                 TAS2770_REG_BOOK,
};

static const struct aa_amp_ops g_tas2770_ops = {
    TAS2770_DVC_LOCK_FLOOR,
    TAS2770_DVC_MAX_ATTEN,
    TAS2770_GAIN_FIELD_MAX,
    Tas2770DvcRegForCentiDb,
    Tas2770AmpGainReg,
    {TAS2770_PWR_CTRL_ACTIVE, TAS2770_PWR_CTRL_MUTE, TAS2770_PWR_CTRL_SHUTDOWN},
    {TAS2770_REG_PAGE, TAS2770_REG_PWR_CTRL, TAS2770_REG_PLAY_CFG2, TAS2770_REG_LAT_INT0, TAS2770_REG_LAT_INT1,
     TAS2770_REG_PLAY_CFG0},
    g_tas2770_rules,
    (uint32_t)(sizeof(g_tas2770_rules) / sizeof(g_tas2770_rules[0])),
    g_tas2770_reads,
    (uint32_t)sizeof(g_tas2770_reads),
    Tas2770PlanInit,
    Tas2770PlanMode,
    Tas2770PlanDvc,
    Tas2770LatchedFault,
    Tas2770CentiDbForDvc,
    Tas2770FullScaleMv,
};

const struct aa_hp_codec_ops *AaHpCodecOps(enum aa_codec_kind kind)
{
    return kind == AA_CODEC_CS42L83 ? &g_cs42l83_ops : NULL;
}

const struct aa_amp_ops *AaAmpOps(enum aa_amp_kind kind)
{
    return kind == AA_AMP_TAS2770 ? &g_tas2770_ops : NULL;
}
