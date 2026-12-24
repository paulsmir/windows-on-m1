/*
 * V/I sense blocks from the ADMAC DPC to the protection model (AA_SPK_SENSE_EVIDENCE builds).
 *
 * Producer (DPC, the glue's stream spin lock): AaFeedPut copies one captured chunk with its sequence number and capture
 * time into a slot; AaFeedTx notes the level of each render chunk the DMA has just read.  Consumer (one passive worker,
 * the speaker lock): AaFeedPeek, SsSenseFeed (speaker_supervisor.h), AaFeedPop.  A slot in use is never written.
 *
 * Nothing is lost silently: every completion takes a sequence number, stored or not, and a completion that comes too
 * early or too late marks its block (`gap`).  Every AaFeedStart / AaFeedStop makes the queued blocks stale (`gen`).
 */
#pragma once

#include "apple_audio_hw.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_FEED_SLOTS 4u /* 200 ms: a worker later than that has lost the evidence anyway */
#define AA_FEED_SAMPLES (AA_SENSE_CHUNK_FRAMES * AA_SENSE_CHANNELS)
#define AA_FEED_CHUNK_TICKS 500000ull   /* 50 ms in 100 ns */
#define AA_FEED_MIN_TICKS 250000ull     /* two completions closer than this, or */
#define AA_FEED_MAX_TICKS 750000ull     /* further apart than this: samples were lost or the clock is wrong */
#define AA_FEED_TX_HISTORY 32u          /* render chunks kept: at least 100 ms down to 3 ms chunks */
#define AA_FEED_TX_MARGIN 300000ull     /* 30 ms around the sense block: one render chunk plus the FIFO */

struct aa_feed_block {
    uint32_t gen;
    uint32_t seq;
    uint32_t gap;            /* 1: the time since the previous completion is wrong */
    uint32_t bad;            /* 1: no data or a wrong length (frames zeroed) */
    uint64_t capture_start;  /* never later than the truth */
    /* the level sent while the PREVIOUS block was captured (known only now): RMS of the render samples, 16-bit scale,
     * smallest and largest render chunk; prev_known 0: not known */
    uint32_t prev_known;
    uint32_t prev_lo[2];
    uint32_t prev_hi[2];
    int16_t frames[AA_FEED_SAMPLES];
};

struct aa_feed_tx {
    uint64_t end;
    uint32_t rms[2];
};

struct aa_feed {
    struct aa_feed_block *slot;
    uint32_t count;
    volatile uint32_t head;  /* next slot to fill (producer) */
    volatile uint32_t tail;  /* next slot to read (consumer) */
    uint32_t gen;
    uint32_t seq;            /* completions since AaFeedInit */
    uint64_t last_end;       /* previous completion of this generation (0 none) */
    uint64_t prev_start;     /* window of the previous block (prev_end 0: none) */
    uint64_t prev_end;
    struct aa_feed_tx tx[AA_FEED_TX_HISTORY];
    uint32_t tx_n;
    uint32_t dropped;        /* blocks with no free slot */
    uint32_t gaps;
};

void AaFeedInit(struct aa_feed *f, struct aa_feed_block *slots, uint32_t count);
void AaFeedStart(struct aa_feed *f);
void AaFeedStop(struct aa_feed *f);
/* 1: a block is queued, run the worker.  0: it was dropped (the next stored block shows the hole in seq). */
int AaFeedPut(struct aa_feed *f, const int16_t *frames, uint32_t nframes, uint64_t end);
/* One completed render chunk: interleaved 32-bit left/right as the DMA read it. */
void AaFeedTx(struct aa_feed *f, const volatile int32_t *pcm, uint32_t nframes, uint64_t end);
/* The oldest block of the current generation (stale ones are discarded), or NULL. */
const struct aa_feed_block *AaFeedPeek(struct aa_feed *f);
void AaFeedPop(struct aa_feed *f);

uint32_t AaFeedSqrt(uint64_t v); /* integer square root (v < 2^64) */

#ifdef __cplusplus
}
#endif
