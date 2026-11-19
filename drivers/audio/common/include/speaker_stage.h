/*
 * Speaker stage ceiling (architect decisions D8 and D11, SPEAKER_STAGE3.md 4.8 / 4.9).
 *
 * A compile-time constant of the build: the loudest amplifier digital-volume code (TAS2770 PLAY_CFG2,
 * attenuation 0.5 dB per step, 0x00 = 0 dB, 0xc8 = -100 dB = the lock floor, 0xc9 = mute) the
 * amp-write gate will ever pass, independent of the protection model, the user level and any
 * runtime state.  A volume write below the code (less attenuation) is raised to it.
 *
 *   default build:        the floor (-100 dB, code 0xc8): the speakers can never be louder;
 *   /p:AaSpkStage=S:      S = -30 dB at the machine gain cap of 16 dBV (code 60 = 0x3c), the first-sound stage.
 *
 * Every build is at most S (enforced below) until the sense loop is validated on hardware (D11).
 * The ceiling holds only at the gain it was computed for, so the gate also caps the amp gain
 * (PLAY_CFG0) at AA_SPK_STAGE_GAIN_CAP_STEP, besides the machine cap and the protection model's
 * step, and requires a gain write before the amp may go ACTIVE (reset default 0x10 = 19 dBV).
 *
 * Arithmetic (4.9): gain 11 dBV + 0.5 dB x step; step 10 = 16 dBV = 6.31 Vrms for a full-scale
 * sine; at -30 dB 0.1995 Vrms = 8.1 mW into 4.9 ohm (16.2 mW for a full-scale square or DC).
 *
 * Macros only (kernel and host builds; no includes).  Owner: track A.  AA_SPK_DVC_CODE matches
 * Tas2770DvcRegForCentiDb (host-tested).
 */
#pragma once

#define AA_SPK_STAGE_FLOOR_CDB (-10000)  /* the lock floor: Tas2770DvcRegForCentiDb -> 0xc8 */
#define AA_SPK_STAGE_S_CDB (-3000)       /* D11: S = -30 dB below full scale at the 16 dBV cap */
#define AA_SPK_STAGE_GAIN_CAP_STEP 10u   /* the gain S is computed at: 11 + 0.5 x 10 = 16 dBV */

/* PLAY_CFG2 code for an attenuation in centi-dB (<= 0): ceil(-cdB / 50), 0 at >= 0 dB, at most
 * 0xc8 (the floor).  Rounds toward more attenuation, like Tas2770DvcRegForCentiDb. */
#define AA_SPK_DVC_CODE(cdb)                                                                      \
    ((cdb) >= 0 ? 0u                                                                              \
                : ((cdb) <= AA_SPK_STAGE_FLOOR_CDB ? 0xc8u                                        \
                                                   : (((unsigned)(-(cdb)) + 49u) / 50u > 0xc8u    \
                                                          ? 0xc8u                                 \
                                                          : ((unsigned)(-(cdb)) + 49u) / 50u)))

#if defined(AA_SPK_STAGE_TEST_UNCAPPED)
/* Host tests of the protection model only (graded limiting in the closed loop): no ceiling. */
#if defined(AA_KERNEL_MODE)
#error "AA_SPK_STAGE_TEST_UNCAPPED is a host-test switch"
#endif
#define AA_SPK_STAGE_CEILING_CDB 0
#define AA_SPK_STAGE_ID 0xffu
#elif defined(AA_SPK_STAGE_S)
#define AA_SPK_STAGE_CEILING_CDB AA_SPK_STAGE_S_CDB
#define AA_SPK_STAGE_ID 1u /* receipts: 0 floor, 1 S */
#else
#define AA_SPK_STAGE_CEILING_CDB AA_SPK_STAGE_FLOOR_CDB
#define AA_SPK_STAGE_ID 0u
#endif

#if AA_SPK_STAGE_CEILING_CDB > AA_SPK_STAGE_S_CDB && !defined(AA_SPK_STAGE_TEST_UNCAPPED)
#error "speaker stage ceiling louder than S (D11): not allowed until the sense loop is validated"
#endif

/* The loudest PLAY_CFG2 code the gate passes in this build (larger code = more attenuation). */
#define AA_SPK_STAGE_CEILING_DVC AA_SPK_DVC_CODE(AA_SPK_STAGE_CEILING_CDB)
