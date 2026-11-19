/*
 * Speaker link (Track B, SPEAKER_STAGE3.md 5b P3 TX part): the machine table's speaker
 * frontend/backend routing as an aa_link_config, built only for the speaker model's own link
 * action.  This is where the stage-1 forbidden-speaker-port guard is lifted, and nowhere else
 * (named review item "speaker ports"):
 *   - the headphone link (AaMachineHeadphoneLink) keeps the speaker ports in forbidden_port_mask, so
 *     every headphone plan refuses them;
 *   - a link that addresses the speaker ports exists only as the return of AaMachineSpeakerLink, which
 *     refuses unless the speaker model is enabled and the action passed is exactly the link action
 *     (FSM_PREPARE / FSM_START / FSM_STOP / FSM_UNPREPARE) that AaSpkNext(model) returns now: the
 *     model's decision, made under the model's lock, is the only key;
 *   - that link carries the headphone port as forbidden, so the speaker plans can never touch the jack.
 * Format (Asahi macaudio.c, Secondary FE + the machine DT's "Speakers" link): FE cluster as clock provider, I2S,
 * IB_IF, BCLK = bclk_ratio x fs (256), slot width 32, 8 slots with the FE TX mask 0xff cropped to the
 * stream's 2 channels (slots 0 and 1), one BE per port, each port fed the FE's TXA data.  The amps take
 * slot 0 (left, port 0) and slot 1 (right, port 1) - their TDM_CFG3 is the amp backend's (Track A).
 * Pure computation, host-tested (apple_audio_spk_stream_test.c).
 */
#pragma once

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"
#include "apple_audio_spk_model.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 0 and *out filled when `a` is the speaker model's current link action (see above); -1 otherwise, and
 * for a machine without speakers, a rate other than the protection model's (AA_SPK_RATE), or a table
 * that routes the speakers over the headphone port. */
int AaMachineSpeakerLink(const struct aa_machine *m, uint32_t sample_rate, const struct aa_spk_model *model,
                         struct aa_spk_act a, struct aa_link_config *out);

/* The speaker TX ADMAC channel from the machine table: 0 and *ch when it is a TX (even) channel of the
 * controller that no headphone direction uses; -1 otherwise (fail closed: the speaker stream cannot
 * start).  For a speaker FE on cluster 1 the SoC rule gives 4 = 4 x cluster + 0 (DT dma-names tx1a). */
int AaMachineSpeakerAdmacChannel(const struct aa_machine *m, uint32_t *ch);

/* Sense capture (stage 1, diagnostic): the consumer link of the machine's sense FE on the speaker ports
 * (link->consumer = 1, 16 x 16-bit slots, 4 channels), built only for the speaker model's current SENSE_START
 * or SENSE_STOP - the same key as the speaker link.  Every provider plan refuses it (no port, NCO or FE
 * clock write); its forbidden port is the jack's.  -1 for a machine without sense, another rate or action. */
int AaMachineSenseLink(const struct aa_machine *m, uint32_t sample_rate, const struct aa_spk_model *model,
                       struct aa_spk_act a, struct aa_link_config *out);

/* The sense RX ADMAC channel: 0 and *ch when it is the RXB channel of the sense FE (4 x cluster + 3, an odd
 * channel) that no other direction uses; -1 otherwise.  E.g. a sense FE on cluster 2: 11 = rx2b. */
int AaMachineSenseAdmacChannel(const struct aa_machine *m, uint32_t *ch);

#ifdef __cplusplus
}
#endif
