/*
 * SpkSenseRcpt v1 (sense stage 1, docs/drivers/audio/SENSE_CAPTURE_STAGE0.md): the amps' own V/I sense capture as a
 * DIAGNOSTIC receipt.  The protection model never reads it (ceiling-only mode stays as it is); the speaker-path
 * receipts (SpkLinkRcpt, SpkAmpRcpt, SpkPcmRcpt) stay byte-comparable with EXP2774, so everything the sense path
 * records - including the SDZ guard FACTS word that proves ps_mca2 on before the first cluster-2 write - is here.
 *
 * Per completed sense chunk (AA_SENSE_CHUNK_FRAMES = 2400 frames = 50 ms = 50 periods of 1 kHz at 48 kHz) and per
 * channel (L I, L V, R I, R V: the amps' imon/vmon slots, speakersafetyd channels 0..3):
 *   - mean, AC RMS (about the mean), min/max, rail hits (|x| >= 32767);
 *   - the 1 kHz fundamental: the exact DFT bin over whole periods (no window, no leakage), Q30 cosine table;
 *   - the residual = AC energy - fundamental energy (noise + every harmonic), THD+N = residual / fundamental, judged
 *     only when the fundamental is at least AA_SNR_FUND_MIN_Q8 (1 LSB rms);
 * plus the first AA_SNR_RAW_FRAMES frames of the last chunk.  Integer arithmetic only (the driver runs it in the
 * ADMAC DPC).  Values in LSB x 256 (q8); THD+N in parts per million.
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_SNR_VERSION 4u /* v2 (after EXP2780): amp-state tags, ACTIVE-only lines, harmonics 2..10 of the V channels;
                           * v3: phase-coherent sums (the silent waveform check at the lowest volume step);
                           * v4 (after EXP3318): harmonics 2..10 of the I channels, to tell the amplifier from its V sense */
#define AA_SNR_COH_BANKS 2u
#define AA_SNR_HARMONICS 10u /* the fundamental and harmonics 2..10 (10 kHz, below Nyquist) */
#define AA_SNR_RAW_FRAMES 64u
#define AA_SNR_FUND_MIN_Q8 256u /* 1 LSB rms: below it no THD+N is judged */
#define AA_SNR_THDN_NONE 0xffffffffu

/* Register read-backs (glue): points and ids. */
enum aa_snr_point { AA_SNR_PT_BEFORE = 0, AA_SNR_PT_STARTED = 1, AA_SNR_PT_STOP = 2, AA_SNR_POINTS = 3 };
enum aa_snr_reg {
    /* the sense FE cluster's own registers (block of the sense cluster, below the port registers) */
    AA_SNR_R_STATUS = 0, AA_SNR_R_MCLK_CONF, AA_SNR_R_SYNCGEN_STATUS, AA_SNR_R_SYNCGEN_MCLK_SEL, AA_SNR_R_SYNCGEN_HI,
    AA_SNR_R_SYNCGEN_LO, AA_SNR_R_TX_CONF, AA_SNR_R_TX_BITSTART, AA_SNR_R_RX_STATUS, AA_SNR_R_RX_PORT, AA_SNR_R_RX_CONF,
    AA_SNR_R_RX_BITSTART, AA_SNR_R_RX_MASK0, AA_SNR_R_RX_MASK1,
    /* the headphone port's registers (the block of the jack port: the coexistence check - never written by sense) */
    AA_SNR_R_HP_ENABLES, AA_SNR_R_HP_CLOCK_SEL, AA_SNR_R_HP_DATA_SEL,
    /* DMA adapter B of the sense cluster */
    AA_SNR_R_SW_B,
    /* the sense ADMAC channel and the RX SRAM size */
    AA_SNR_R_AD_CHAN_CTL, AA_SNR_R_AD_CARVEOUT, AA_SNR_R_AD_BUS_WIDTH, AA_SNR_R_AD_FIFOCTL, AA_SNR_R_AD_INTMASK,
    AA_SNR_R_AD_RX_SRAM,
    AA_SNR_REGS
};
#define AA_SNR_NOT_READ 0xffffffffu

struct aa_snr_chan {
    int32_t mean_q8;        /* last chunk */
    uint32_t ac_rms_q8;     /* last chunk, about the mean */
    uint32_t fund_rms_q8;   /* last chunk: the 1 kHz bin */
    uint32_t resid_rms_q8;  /* last chunk: AC minus the fundamental */
    uint32_t thdn_ppm;      /* last chunk; AA_SNR_THDN_NONE below AA_SNR_FUND_MIN_Q8 */
    uint32_t thdn_ppm_max;  /* over every judged chunk (0: none judged) */
    uint32_t ac_rms_q8_min; /* noise floor range over every chunk */
    uint32_t ac_rms_q8_max;
    int16_t min, max;       /* over every chunk */
    uint32_t rail_hits;     /* over every chunk */
};

/* v2: the same lines over the chunks tagged ACTIVE only (the amps-off chunks of EXP2780 carried transients). */
struct aa_snr_act {
    uint32_t ac_rms_q8_min; /* noise floor range over the ACTIVE chunks (0xffffffff / 0: none yet) */
    uint32_t ac_rms_q8_max;
    uint32_t rail_hits;
    uint32_t thdn_ppm_max;  /* broadband THD+N maximum over the judged ACTIVE chunks (recorded, not judged) */
};

struct aa_snr {
    uint32_t version;      /* AA_SNR_VERSION */
    uint32_t bytes;        /* AA_SNR_BYTES */
    uint32_t chunk_frames; /* AA_SENSE_CHUNK_FRAMES */
    uint32_t chunks;       /* analysed */
    uint32_t short_chunks; /* of another length (or no data): counted, not analysed */
    /* glue (speaker_stream.c) */
    uint32_t starts;       /* SENSE_START attempts */
    uint32_t start_status; /* NTSTATUS of the last attempt */
    uint32_t stops;
    uint32_t admac_errors; /* sense channel errors (the capture stopped; speakers unaffected) */
    uint32_t facts;        /* SDZ guard FACTS (0xcc) read before the first cluster-2 write; bit 1 = platform ok =
                            * m1n1 A1 polled every mca-switch gate (MCA2 included) to ACTIVE; 0 = not read */
    uint32_t elapsed_us;   /* first to last chunk completion: rate = (chunks - 1) x chunk_frames / elapsed */
    uint32_t max_gap_us;   /* largest interval between two completions */
    uint32_t read_ok[AA_SNR_POINTS]; /* bit per id: reg[point][id] was read (0xffffffff alone is a value, e.g. a
                                      * slot mask; AA_SNR_NOT_READ only marks the unread ones) */
    uint32_t reg[AA_SNR_POINTS][AA_SNR_REGS];
    struct aa_snr_chan ch[AA_SENSE_CHANNELS];
    int16_t raw[AA_SNR_RAW_FRAMES * AA_SENSE_CHANNELS];
    /* v2 */
    uint32_t active_chunks; /* analysed chunks the glue tagged ACTIVE (amps ACTIVE over the whole chunk) */
    uint32_t other_chunks;  /* analysed chunks not tagged ACTIVE */
    struct aa_snr_act act[AA_SENSE_CHANNELS];
    uint32_t thd_ppm[2];    /* per V channel: sqrt(sum of harmonic 2..10 energies / fundamental energy) over the ACTIVE
                             * chunks, power-averaged; AA_SNR_THDN_NONE while the average fundamental is < 1 LSB rms */
    uint32_t thd_rsvd[2];
    uint8_t v_ch[2];        /* the V channels (speakersafetyd vs_chan; default 1 and 3) */
    uint16_t v_rsvd;
    uint64_t fund_e[AA_SENSE_CHANNELS];           /* fundamental energy summed over the ACTIVE chunks */
    uint64_t harm_e[2][AA_SNR_HARMONICS - 1u];    /* per V channel, harmonics 2..10, summed over the ACTIVE chunks */
    /* v3: cosine and sine sums of the ACTIVE chunks of ONE capture (AaSnrCaptureReset at each SENSE_START), in
     * LSB x 256.  The tone and the capture share one bit clock and a chunk is a whole number of periods, so the tone
     * adds in phase while the noise does not: 60 s resolve ~0.01 LSB, far below the energy sums above.  ACTIVE chunks
     * alternate between two banks; amplitude (LSB peak) = 2 / N / 256 x |mean of both bank means|, its noise = half of
     * |their difference| on the same scale. */
    uint32_t coh_chunks[AA_SNR_COH_BANKS];
    int64_t coh_f[AA_SNR_COH_BANKS][AA_SENSE_CHANNELS][2];              /* the fundamental, every channel */
    int64_t coh_h[AA_SNR_COH_BANKS][2][AA_SNR_HARMONICS - 1u][2];       /* harmonics 2..10, the V channels */
    /* v4: the same for the two I channels = the two that are not V, in ascending order.  A harmonic of the amplifier's
     * output is in both, one that only the V sense makes is not in the current.  Phase of A cos(w t + phase):
     * atan2(-sine sum, cosine sum). */
    int64_t coh_i[AA_SNR_COH_BANKS][2][AA_SNR_HARMONICS - 1u][2];
};
#define AA_SNR_V1_BYTES ((12u + AA_SNR_POINTS) * 4u + AA_SNR_POINTS * AA_SNR_REGS * 4u + AA_SENSE_CHANNELS * 40u + \
                         AA_SNR_RAW_FRAMES * AA_SENSE_CHANNELS * 2u)
#define AA_SNR_V2_BYTES (AA_SNR_V1_BYTES + 8u + AA_SENSE_CHANNELS * 16u + 16u + 4u + AA_SENSE_CHANNELS * 8u + \
                         2u * (AA_SNR_HARMONICS - 1u) * 8u)
#define AA_SNR_V3_BYTES (AA_SNR_V2_BYTES + AA_SNR_COH_BANKS * (4u + AA_SENSE_CHANNELS * 16u + \
                                                               2u * (AA_SNR_HARMONICS - 1u) * 16u))
#define AA_SNR_BYTES (AA_SNR_V3_BYTES + AA_SNR_COH_BANKS * 2u * (AA_SNR_HARMONICS - 1u) * 16u)

/* Zeroes the analysis and the glue fields; sets version, bytes, chunk_frames and every register NOT_READ. */
void AaSnrReset(struct aa_snr *r);
/* A new capture (one tone) starts: everything analysed starts over, so that a loud tone does not stay in the averages
 * of the next one; the glue's counters, the FACTS word, the register read-backs and the V channels stay. */
void AaSnrCaptureReset(struct aa_snr *r);
/* One completed chunk of interleaved 16-bit frames (AA_SENSE_CHANNELS per frame).  Anything but
 * AA_SENSE_CHUNK_FRAMES frames (or no data) counts in short_chunks and is not analysed.  `active`: the glue's tag -
 * the amps were ACTIVE over the whole chunk; only such chunks feed the act[] lines, fund_e, harm_e and thd_ppm. */
void AaSnrChunk(struct aa_snr *r, const int16_t *frames, uint32_t nframes, int active);
/* The voltage channels (machine protection table vs_chan); out-of-range values leave them unchanged. */
void AaSnrSetVoltageChannels(struct aa_snr *r, uint32_t left, uint32_t right);

/*
 * SpkRingRcpt v1 (0.1.12.27, after EXP3308): the V words of the ACTIVE chunks of one capture, summed at their place in
 * the speaker ring.  Capture and playback share one bit clock, so whatever the amplifiers repeat once per ring - or per
 * any whole part of it - adds up at the same places, while a correct 1 kHz tone cancels (48 frames do not divide the
 * ring) and the noise averages out: 60 s of a 2560-frame ring = 1125 laps, 8.6 LSB rms -> 0.26 per place.
 * Two banks, changed every 16 chunks: their product keeps what repeats and drops the noise.  16 chunks are a whole
 * number of laps of a 2560-frame ring and of tone periods at every place (15 laps), so the tone cancels inside a bank.
 */
#define AA_RING_VERSION 1u
#define AA_RING_FRAMES_MAX 2560u
#define AA_RING_BANK_CHUNKS 16u
struct aa_ring {
    uint32_t version, bytes;
    uint32_t capture;      /* SENSE_START number (aa_snr.starts) */
    uint32_t frames;       /* of the ring; 0: none this receipt can hold, nothing summed */
    uint32_t chunk_frames;
    uint32_t chunks;       /* of the capture: the place in the ring */
    uint32_t added;        /* ACTIVE chunks summed */
    uint32_t short_chunks; /* without data */
    uint8_t v_ch[2];
    uint16_t rsvd;
    uint32_t rsvd2;
    uint16_t n[2][AA_RING_FRAMES_MAX];       /* per bank: words summed at a place */
    int32_t sum[2][2][AA_RING_FRAMES_MAX];   /* per bank and V channel, LSB */
};
#define AA_RING_BYTES (40u + 2u * AA_RING_FRAMES_MAX * 2u + 4u * AA_RING_FRAMES_MAX * 4u)
void AaRingReset(struct aa_ring *g, uint32_t ring_frames, uint32_t left, uint32_t right);
/* One completed chunk, as for AaSnrChunk: every one moves the place, only an ACTIVE one with data is summed. */
void AaRingChunk(struct aa_ring *g, const int16_t *frames, uint32_t nframes, int active);

/* Where read-back id `id` lives for a sense cluster, the headphone port, the sense ADMAC channel and IRQ index:
 * 0 and *block (AA_BLOCK_*), *unit, *offset as in an aa_op; -1 for an unknown id. */
int AaSnrRegAddr(uint32_t id, uint32_t sense_cluster, uint32_t hp_port, uint32_t admac_ch, uint32_t irq_index,
                 uint8_t *block, uint8_t *unit, uint32_t *offset);

#ifdef __cplusplus
}
#endif
