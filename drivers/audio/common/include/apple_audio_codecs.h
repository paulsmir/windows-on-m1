/*
 * Part backends: Cirrus CS42L83 headphone codec and the TI TAS2770-family
 * speaker amplifier (TAS5770L).  Part facts only: bus addresses, GPIO pins,
 * gain caps and which part a machine uses come from the machine table.
 *
 * Register addresses and the PLL configuration rows are hardware facts from
 * the CS42L42 datasheet table 4-5 / TAS2770 datasheet as reflected in the
 * Asahi cs42l42 / tas2770 drivers (read-only reference, GPL - nothing copied;
 * every value below is re-derived and cited in DESIGN.md).
 */
#pragma once

#include "apple_audio_hw.h"
#include "apple_audio_amp.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Part kinds the machine table selects (aa_codec_desc.kind, aa_amp_desc.kind -> AaHpCodecOps / AaAmpOps). */
enum aa_codec_kind {
    AA_CODEC_NONE = 0,
    AA_CODEC_CS42L83 = 1 /* M1 generation; later SoCs: add a CS42L84 backend */
};

enum aa_amp_kind {
    AA_AMP_NONE = 0,
    AA_AMP_TAS2770 = 1 /* TAS5770L uses the TAS2770 register map */
};

/* ---------------------------------------------------------------- CS42L83 */
/* 16-bit register = (page << 8) | low; I2C access writes the page to 0x00
 * first, then the low byte (m1n1 audio_capture.py, CS42L42 datasheet). */
#define CS42L83_I2C_ADDR 0x48u
#define CS42L83_REG_PAGE 0x00u
#define CS42L83_DEVID_AB 0x1001u
#define CS42L83_DEVID_CD 0x1002u
#define CS42L83_DEVID_E 0x1003u
#define CS42L83_CHIP_ID 0x42a83u
#define CS42L83_TSRS_PLUG_STATUS 0x130fu
#define CS42L83_TS_PLUG 0x04u
#define CS42L83_TS_UNPLUG 0x08u
#define CS42L83_TSENSE_CTL 0x1113u
#define CS42L83_TSENSE_TS_INV 0x80u
#define CS42L83_HS_CLAMP_DISABLE 0x1129u
#define CS42L83_TIPSENSE_CTL 0x1b73u
#define CS42L83_MISC_DET_CTL 0x1b74u
#define CS42L83_MIC_DET_CTL1 0x1b75u
/* Headset bias / type detection (include/sound/cs42l42.h field layout). */
#define CS42L83_HSDET_CTL2 0x1120u        /* CTRL[7:6] SET[5:4] HSBIAS_REF[3] AUTO_TIME[1:0] */
#define CS42L83_HS_DET_STATUS 0x1124u     /* TYPE[1:0] */
#define CS42L83_CODEC_STATUS 0x1308u      /* sticky: PDN_DONE[0] HSDET_AUTO_DONE[1] */
#define CS42L83_CODEC_INT_MASK 0x131bu
#define CS42L83_HSDET_AUTO_DONE 0x02u
#define CS42L83_HSBIAS_SC_AUTOCTL 0x1b70u /* SENSE_EN[7] AUTO_HIZ[6] TIP_SENSE_EN[5] TRIP[2:0] */
#define CS42L83_DET_INT2_MASK 0x1b7au
#define CS42L83_HS_BIAS_CTL 0x1c03u       /* RAMP[1:0] */
#define CS42L83_DAC_CTL2 0x1f06u          /* PULLDOWN[7:4] LOAD[3] CLAMP[2] HPF[1] MON[0] */
#define CS42L83_HSBIAS_RAMP_SLOW 2u       /* binding default (no DT override on current machines) */

enum cs42l83_jack {
    CS42L83_JACK_UNPLUGGED = 0,
    CS42L83_JACK_TRANSITION = 1,
    CS42L83_JACK_PLUGGED = 3
};
#define CS42L83_MCLK_CTL 0x1009u
#define CS42L83_MCLK_CTL_INTERNAL_FS 0x02u
#define CS42L83_PWR_CTL1 0x1101u
#define CS42L83_PWR_ASP_DAO_PDN 0x80u
#define CS42L83_PWR_ASP_DAI_PDN 0x40u
#define CS42L83_PWR_MIXER_PDN 0x20u
#define CS42L83_PWR_EQ_PDN 0x10u
#define CS42L83_PWR_HP_PDN 0x08u
#define CS42L83_PWR_ADC_PDN 0x04u
#define CS42L83_PWR_PDN_ALL 0x01u
#define CS42L83_PWR_PLAYBACK (CS42L83_PWR_ASP_DAI_PDN | CS42L83_PWR_MIXER_PDN | CS42L83_PWR_HP_PDN)
#define CS42L83_ASP_CLK_CFG 0x1207u
#define CS42L83_ASP_SCLK_EN 0x20u
#define CS42L83_ASP_FRM_CFG 0x1208u
#define CS42L83_HP_ADC_EN_TIME_US 20000u
#define CS42L83_OSC_SWITCH 0x1107u
#define CS42L83_OSC_SWITCH_SCLK_PRESENT 0x01u
#define CS42L83_MCLK_SRC_SEL 0x1201u
#define CS42L83_MCLK_SRC_SEL_PLL 0x01u
#define CS42L83_FSYNC_PW_LOWER 0x1203u
#define CS42L83_FSYNC_PW_UPPER 0x1204u
#define CS42L83_FSYNC_P_LOWER 0x1205u
#define CS42L83_FSYNC_P_UPPER 0x1206u
#define CS42L83_FS_RATE_EN 0x1209u
#define CS42L83_IN_ASRC_CLK 0x120au
#define CS42L83_OUT_ASRC_CLK 0x120bu
#define CS42L83_PLL_DIV_CFG1 0x120cu
#define CS42L83_PLL_LOCK_STATUS 0x130eu
#define CS42L83_PLL_CTL1 0x1501u
#define CS42L83_PLL_DIV_FRAC0 0x1502u
#define CS42L83_PLL_DIV_FRAC1 0x1503u
#define CS42L83_PLL_DIV_FRAC2 0x1504u
#define CS42L83_PLL_DIV_INT 0x1505u
#define CS42L83_PLL_CTL3 0x1508u
#define CS42L83_PLL_CAL_RATIO 0x150au
#define CS42L83_PLL_CTL4 0x151bu
#define CS42L83_ASP_TX_SZ_EN 0x2901u
#define CS42L83_ASP_TX_CH_EN 0x2902u
#define CS42L83_ASP_TX_CH_AP_RES 0x2903u
#define CS42L83_PWR_CAPTURE (CS42L83_PWR_ASP_DAO_PDN | CS42L83_PWR_ADC_PDN)
/* Capture path, read back for receipts only (Linux include/sound/cs42l42.h: ADC_CTL PAGE_1D+0x01, ADC_VOLUME
 * PAGE_1D+0x03, ADC_WNF_HPF_CTL PAGE_1D+0x04; reset defaults 0x00 / 0x00 / 0x71, which neither Linux nor this driver
 * changes). */
#define CS42L83_ADC_CTL 0x1d01u
#define CS42L83_ADC_VOLUME 0x1d03u
#define CS42L83_ADC_WNF_HPF_CTL 0x1d04u
#define CS42L83_HP_CTL 0x2001u
#define CS42L83_HP_CTL_MUTE_AB 0x0cu
#define CS42L83_MIXER_CHA_VOL 0x2301u
#define CS42L83_MIXER_CHB_VOL 0x2303u
#define CS42L83_SP_RX_CH_SEL 0x2501u
#define CS42L83_ASP_RX_DAI0_EN 0x2a01u
#define CS42L83_ASP_RX_DAI0_CH1_AP_RES 0x2a02u
#define CS42L83_ASP_RX_DAI0_CH2_AP_RES 0x2a05u

#define CS42L83_CLOCK_SWITCH_DELAY_US 150u
#define CS42L83_PLL_DIVOUT_TIME_US 800u
#define CS42L83_PLL_LOCK_POLL_US 250u
#define CS42L83_PLL_LOCK_TIMEOUT_US 1250u

/* One PLL operating point (CS42L42 datasheet table 4-5). */
struct cs42l83_pll_row {
    uint32_t sclk_hz;
    uint8_t mclk_src_sel; /* 0: SCLK used directly, 1: PLL */
    uint8_t sclk_prediv;
    uint8_t pll_div_int;
    uint32_t pll_div_frac;
    uint8_t pll_mode;
    uint8_t pll_divout;
    uint32_t mclk_int_hz;
    uint8_t pll_cal_ratio;
    uint8_t n;
};

/* Picks the first row with sclk == sclk_hz and mclk_int % rate == 0. */
const struct cs42l83_pll_row *Cs42l83FindPllRow(uint32_t sclk_hz, uint32_t sample_rate);

/*
 * Codec bring-up after reset (cs42l42 init semantics): global power on, all
 * blocks powered down; ASP consumer (MCA provides SCLK/LRCLK), I2S 50/50
 * frame, 1.0 SCLK frame delay, LRCLK inverted (Apple codec links use IB_IF).
 */
int Cs42l83PlanInit(struct aa_plan *plan);

/*
 * Stream configuration for headphone playback (hw_params): ASP RX slot
 * formats, PLL dividers, LRCLK period/width and the ASRC clocks.  Does not
 * start the PLL and keeps the headphone output muted.
 */
int Cs42l83PlanPlaybackConfigure(uint32_t sclk_hz, uint32_t sample_rate, uint32_t channels,
                                 uint32_t sample_bytes, struct aa_plan *plan);
/* Unmute sequence (needs SCLK running): power DAI/mixer/HP + SCLK enable
 * (20 ms settle), PLL start, lock wait, switch to PLL,
 * SCLK present, HP unmute.  AA_OP_EXPECT_CLEAR is not used; the executor polls
 * PLL_LOCK_STATUS bit 0 for CS42L83_PLL_LOCK_TIMEOUT_US where the plan carries
 * an AA_OP_DELAY_US of that length right after the PLL start. */
int Cs42l83PlanPlaybackUnmute(const struct cs42l83_pll_row *row, struct aa_plan *plan);
/* Mute sequence (SCLK must still be running): HP mute, back to oscillator,
 * PLL disconnect, PLL stop, then playback blocks powered down. */
int Cs42l83PlanPlaybackMute(struct aa_plan *plan);

/*
 * Tip-sense (plug) detection, cs42l42 setup_hs_type_detect semantics:
 * DETECT_MODE 0 (HP and ADC are off), latch analog controls to VP, event
 * status select 0, ground clamps removed, TSENSE TS_INV set, TIPSENSE ctrl 3,
 * inversion = !ts_inv (machine/DT `cirrus,ts-inv`), debounce 2.  Headset-type
 * thresholds and tip-sense debounce times are left at reset defaults (their
 * named values live in a binding header not in the local sources).
 */
int Cs42l83PlanJackDetectInit(int ts_inv, struct aa_plan *plan);
/* TSRS_PLUG_STATUS -> state ((reg & 0x0c) >> 2: 3 plugged, 0 unplugged, else transition). */
enum cs42l83_jack Cs42l83JackDecode(uint8_t tsrs_plug_status);

/*
 * Headset-mic capture (cs42l42 hw_params capture + DAPM): ASP TX channel 1 on
 * the low LRCLK phase, channel 2 high, resolution from sample_bytes, plus the
 * same PLL/LRCLK/ASRC configuration as playback; power-up = SCLK enable, ASP
 * DAO + ADC on (20 ms), ASP TX enable, SDOUT1/2 enable.  The PLL start lives
 * in the unmute plan and is shared with playback.
 *
 * Headset type detection (cs42l42_init_hs_type_detect / _process_hs_type_detect,
 * polled): button-detect interrupts masked, HSBIAS grounded, auto HS-bias
 * defaults (trip 3), HSDET manual/disabled, DAC_CTL2 pulldown 8 + clamp + HPF +
 * mon, HSBIAS 2.7 V, wait ramp_us, HSDET automatic, then poll the sticky
 * HSDET_AUTO_DONE for at most detect_timeout_us.  The CODEC_INT_MASK bit stays
 * masked: the driver polls (hypothesis H-J2a: the sticky bit latches while
 * masked; checked at the headset checkpoint).  ramp_us is the RAMP_SLOW
 * settling time; its value is a machine-table parameter, not a code constant.
 * Finish: HSDET automatic/disabled.  Bias-off (unplug/release): HSBIAS grounded.
 */
int Cs42l83PlanHsTypeDetectStart(uint32_t ramp_us, uint32_t detect_timeout_us, struct aa_plan *plan);
int Cs42l83PlanHsTypeDetectFinish(struct aa_plan *plan);
int Cs42l83PlanHsBiasOff(struct aa_plan *plan);
enum cs42l83_hs_type { CS42L83_HS_CTIA = 0, CS42L83_HS_OMTP = 1, CS42L83_HS_HEADPHONE = 2, CS42L83_HS_INVALID = 3 };
/* HS_DET_STATUS -> type; HEADPHONE/INVALID need the manual fallback (not planned yet). */
enum cs42l83_hs_type Cs42l83HsTypeDecode(uint8_t hs_det_status);
/* 1 when the type carries a microphone usable by the capture path. */
int Cs42l83HsTypeHasMic(enum cs42l83_hs_type t);

/* ASP TX format only (no clock registers): safe while the link PLL runs. */
int Cs42l83PlanCaptureFormat(uint32_t sample_bytes, struct aa_plan *plan);
/* Headphone output mute bits only (HP_CTL MUTE_A/B); clocks and power untouched. */
int Cs42l83PlanHpMute(int mute, struct aa_plan *plan);
int Cs42l83PlanCaptureConfigure(uint32_t sclk_hz, uint32_t sample_rate, uint32_t sample_bytes, struct aa_plan *plan);
int Cs42l83PlanCapturePowerUp(struct aa_plan *plan);
int Cs42l83PlanCapturePowerDown(struct aa_plan *plan);

/* Device id from DEVID_AB, DEVID_CD, DEVID_E (upper nibble). */
uint32_t Cs42l83DeviceId(uint8_t ab, uint8_t cd, uint8_t e);

/*
 * Headphone mixer ramp (MIXER_CHA_VOL/CHB_VOL, 1 dB per code, 0x3f = mute per
 * the cs42l42 mixer TLV with its mute flag): writes both channels per step,
 * moves monotonically from from_db to to_db (both <= 0, -63 = mute) in at most
 * step_db per step, step_us between steps, and ends exactly at to_db.  The
 * step is widened just enough for the whole ramp to fit one plan (at most
 * ceil(63/16) = 4 dB for the full range), so every target in -63..0 builds.
 */
int Cs42l83PlanMixerRamp(int32_t from_db, int32_t to_db, uint32_t step_db, uint32_t step_us, struct aa_plan *plan);
#define CS42L83_MIXER_MUTE_DB (-63)

/* Headphone digital mixer volume: 0..-63 dB in 1 dB steps, register value is
 * the attenuation in dB (mixer_tlv -63..0, inverted 6-bit field). */
uint32_t Cs42l83MixerVolumeReg(int32_t gain_db);

/* ---------------------------------------------------------------- TAS2770 family */
#define TAS2770_REG_PWR_CTRL 0x02u
#define TAS2770_PWR_CTRL_MASK 0x03u
#define TAS2770_PWR_CTRL_ACTIVE 0x00u
#define TAS2770_PWR_CTRL_MUTE 0x01u
#define TAS2770_PWR_CTRL_SHUTDOWN 0x02u
#define TAS2770_REG_PLAY_CFG0 0x03u /* amp gain: 11 dBV + 0.5 dB * value, 0..0x14 */
#define TAS2770_REG_PLAY_CFG2 0x05u /* digital volume: attenuation 0.5 dB * value, 0..0xc9 */
#define TAS2770_DVC_MAX_ATTEN 0xc9u
#define TAS2770_REG_LAT_INT0 0x24u  /* bit1 OCE, bit0 OTE */
#define TAS2770_REG_LAT_INT1 0x25u  /* bit3 VBAT OV, bit2 VBAT UV, bit1 brownout */

#define TAS2770_AMP_GAIN_MAX_STEP 0x14u
#define TAS2770_DVC_LOCK_FLOOR 0xc8u /* control value 1 = -100 dB: "locked" */

#define TAS2770_REG_PAGE 0x00u
#define TAS2770_REG_SW_RST 0x01u
#define TAS2770_REG_TDM_CFG0 0x0au
#define TAS2770_REG_TDM_CFG1 0x0bu
#define TAS2770_REG_TDM_CFG2 0x0cu
#define TAS2770_REG_TDM_CFG3 0x0du
#define TAS2770_REG_TDM_CFG4 0x0eu
#define TAS2770_TDM_CFG4_TX_KEEPER 0x20u /* keep driving idle SDOUT slots (Linux TAS2770_TDM_CFG_REG4_TX_KEEPER) */
#define TAS2770_TDM_CFG4_TX_FILL 0x10u   /* 1 = Hi-Z, 0 = zeros in idle slots (TAS2770_TDM_CFG_REG4_TX_FILL) */
#define TAS2770_REG_TDM_CFG5 0x0fu /* VSENSE slot + enable */
#define TAS2770_REG_TDM_CFG6 0x10u /* ISENSE slot + enable */
#define TAS2770_REG_BOOK 0x7fu
#define TAS2770_PWR_SENSE_OFF 0x0cu /* bits 3 (I) / 2 (V): 1 = powered down */
#define TAS2770_LAT0_FAULTS 0x03u   /* OCE | OTE */
#define TAS2770_LAT1_FAULTS 0x0eu   /* VBAT OV | VBAT UV | brownout */

/* One amplifier on an Apple speaker link: struct aa_amp_cfg (apple_audio_amp.h); rx_slot = ASI1 "Left"
 * = TDM_CFG3[3:0]. */
#define TAS2770_GAIN_FIELD_MAX 0x1fu /* PLAY_CFG0 bits 4:0 (bits 7:5 reset default 0) */

/*
 * Amp bring-up after SDZ high: page/book 0, software reset, shutdown with
 * V/I sense powered, TDM format for the Apple link (I2S, IB_IF, 32-bit slots,
 * ASI1 = Left, idle-zero SDOUT), sense slots, capped amp gain.  Never leaves
 * shutdown and never writes the digital volume: the reset leaves it at the
 * part's default and the speaker model's AMP_DVC (SpAmpDvcReg) writes the floor
 * before anything can make the amp ACTIVE.
 */
int Tas2770PlanInit(const struct aa_amp_cfg *cfg, uint8_t amp, struct aa_plan *plan);
/* PWR_CTRL mode bits only (ACTIVE / MUTE / SHUTDOWN), sense stays powered. */
int Tas2770PlanMode(uint8_t amp, uint32_t mode, struct aa_plan *plan);
/* Digital volume register write (the value must come from SpAmpDvcReg). */
int Tas2770PlanDvc(uint8_t amp, uint32_t reg, struct aa_plan *plan);
/* Latched fault decode: non-zero if the amp must be considered failed. */
int Tas2770LatchedFault(uint8_t lat0, uint8_t lat1);

/* Register value for the amp digital volume given an attenuation in
 * hundredths of a dB (<= 0).  Rounds toward MORE attenuation; clamps at the
 * -100 dB lock floor. */
uint32_t Tas2770DvcRegForCentiDb(int32_t gain_cdb);
/* Amp gain register for a requested step; never exceeds the machine's cap
 * (machine table amp_gain_cap_step) nor the part maximum. */
uint32_t Tas2770AmpGainReg(uint32_t requested_step, uint32_t cap_step);

/* Unmute by link clock: looks up the PLL row (fails closed if none). */
int Cs42l83PlanPlaybackUnmuteForClock(uint32_t sclk_hz, uint32_t sample_rate, struct aa_plan *plan);

#ifdef __cplusplus
}
#endif
