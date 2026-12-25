/*
 * Speaker stage ceiling (architect decisions D8 and D11, SPEAKER_STAGE3.md 4.8 / 4.9).
 *
 * A compile-time constant of the build, in centi-dB below full scale: the loudest amplifier digital
 * volume the amp-write gate will ever pass, independent of the protection model, the user level and
 * any runtime state.  A volume write louder than the ceiling is raised to it.  The gate converts the
 * ceiling to the selected amplifier's volume code through its backend (aa_amp_ops.dvc_reg_for_cdb,
 * rounding toward attenuation), so this header carries no register semantics.
 *
 *   default build:        the floor (-100 dB): the speakers can never be louder;
 *   /p:AaSpkStage=silent: -95.5 dB, the endpoint's lowest audible step: the amps run and carry data, yet the
 *                         volume cannot be raised by anyone.  For unattended checks (sheet S-SILENT);
 *   /p:AaSpkStage=S:      S = -30 dB below full scale, the first-sound stage.
 *
 * Every build is at most S (enforced below) until the sense loop is validated on hardware (D11).
 * What S means in power depends on the machine's amplifier gain cap and speaker impedance; the gate
 * caps the amp gain at the machine table's amp_gain_cap_step and requires a gain write before ACTIVE,
 * and tools/generate_audio_contract.py refuses a machine whose cap and impedance put a full-scale
 * square at S above the machine's speakers.stage_s_max_mw (stage_s_worst_mw; for the first machine
 * 16 dBV and 4.9 ohm: 8.1 mW sine, 16.2 mW square).
 *
 * Macros only (kernel and host builds; no includes).  Owner: track A.
 */
#pragma once

#define AA_SPK_STAGE_FLOOR_CDB (-10000)  /* the lock floor, -100 dB */
#define AA_SPK_STAGE_SILENT_CDB (-9550) /* one 0.5 dB step above the endpoint minimum of -96 dB */
#define AA_SPK_STAGE_S_CDB (-3000)       /* D11: S = -30 dB below full scale */

#if defined(AA_SPK_STAGE_TEST_UNCAPPED)
/* Host tests of the protection model only (graded limiting in the closed loop): no ceiling. */
#if defined(AA_KERNEL_MODE)
#error "AA_SPK_STAGE_TEST_UNCAPPED is a host-test switch"
#endif
#define AA_SPK_STAGE_CEILING_CDB 0
#define AA_SPK_STAGE_ID 0xffu
#elif defined(AA_SPK_STAGE_SILENT) && defined(AA_SPK_STAGE_S)
#error "one speaker stage per build"
#elif defined(AA_SPK_STAGE_S)
#define AA_SPK_STAGE_CEILING_CDB AA_SPK_STAGE_S_CDB
#define AA_SPK_STAGE_ID 1u /* receipts: 0 floor, 1 S, 2 silent */
#elif defined(AA_SPK_STAGE_SILENT)
#define AA_SPK_STAGE_CEILING_CDB AA_SPK_STAGE_SILENT_CDB
#define AA_SPK_STAGE_ID 2u
#else
#define AA_SPK_STAGE_CEILING_CDB AA_SPK_STAGE_FLOOR_CDB
#define AA_SPK_STAGE_ID 0u
#endif

#if AA_SPK_STAGE_CEILING_CDB > AA_SPK_STAGE_S_CDB && !defined(AA_SPK_STAGE_TEST_UNCAPPED)
#error "speaker stage ceiling louder than S (D11): not allowed until the sense loop is validated"
#endif
