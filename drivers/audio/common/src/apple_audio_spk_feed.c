/* The sense block queue; see apple_audio_spk_feed.h. */
#include "apple_audio_spk_feed.h"

#if defined(AA_KERNEL_MODE)
#define AA_FEED_BARRIER() KeMemoryBarrier()
#else
#define AA_FEED_BARRIER() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#endif

uint32_t AaFeedSqrt(uint64_t v)
{
    uint64_t r = 0, bit = 1ull << 62;

    while (bit > v)
        bit >>= 2;
    while (bit) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static void NewGeneration(struct aa_feed *f)
{
    f->gen++;
    f->last_end = 0;
    f->prev_start = 0;
    f->prev_end = 0;
    f->tx_n = 0;
}

void AaFeedInit(struct aa_feed *f, struct aa_feed_block *slots, uint32_t count)
{
    unsigned char *b = (unsigned char *)f;
    uint32_t i;

    if (!f)
        return;
    for (i = 0; i < sizeof(*f); i++)
        b[i] = 0;
    f->slot = slots;
    f->count = slots ? count : 0u;
}

void AaFeedStart(struct aa_feed *f)
{
    if (f)
        NewGeneration(f);
}

void AaFeedStop(struct aa_feed *f)
{
    if (f)
        NewGeneration(f);
}

/* The smallest and largest render level around the previous block, when the history covers it on both sides. */
static void PrevLevel(const struct aa_feed *f, struct aa_feed_block *b)
{
    uint64_t from, to;
    uint32_t i, k, n = f->tx_n < AA_FEED_TX_HISTORY ? f->tx_n : AA_FEED_TX_HISTORY;
    int before = 0, after = 0;

    b->prev_known = 0;
    for (k = 0; k < 2u; k++) {
        b->prev_lo[k] = 0xffffffffu;
        b->prev_hi[k] = 0;
    }
    if (!f->prev_end || f->prev_start < AA_FEED_TX_MARGIN)
        return;
    from = f->prev_start - AA_FEED_TX_MARGIN;
    to = f->prev_end + AA_FEED_TX_MARGIN;
    for (i = 0; i < n; i++) {
        const struct aa_feed_tx *t = &f->tx[i];
        if (t->end < from) {
            before = 1;
            continue;
        }
        if (t->end >= f->prev_end)
            after = 1;
        if (t->end > to)
            continue;
        for (k = 0; k < 2u; k++) {
            if (t->rms[k] < b->prev_lo[k])
                b->prev_lo[k] = t->rms[k];
            if (t->rms[k] > b->prev_hi[k])
                b->prev_hi[k] = t->rms[k];
        }
    }
    b->prev_known = (before && after && b->prev_lo[0] != 0xffffffffu) ? 1u : 0u;
}

int AaFeedPut(struct aa_feed *f, const int16_t *frames, uint32_t nframes, uint64_t end)
{
    struct aa_feed_block *b;
    uint64_t start = end > AA_FEED_CHUNK_TICKS ? end - AA_FEED_CHUNK_TICKS : 0;
    uint32_t i, gap = 0;

    if (!f)
        return 0;
    f->seq++;
    if (f->last_end) {
        gap = end < f->last_end + AA_FEED_MIN_TICKS || end > f->last_end + AA_FEED_MAX_TICKS;
        if (f->last_end < start)
            start = f->last_end; /* the older of the two: evidence is never taken for younger than it is */
        f->gaps += gap;
    }
    f->last_end = end;
    if (!f->count || f->head - f->tail >= f->count) {
        f->dropped++;
        f->prev_start = start;
        f->prev_end = end;
        return 0;
    }
    b = &f->slot[f->head % f->count];
    b->gen = f->gen;
    b->seq = f->seq;
    b->gap = gap;
    b->bad = (!frames || nframes != AA_SENSE_CHUNK_FRAMES) ? 1u : 0u;
    b->capture_start = start;
    PrevLevel(f, b);
    f->prev_start = start;
    f->prev_end = end;
    for (i = 0; i < AA_FEED_SAMPLES; i++)
        b->frames[i] = b->bad ? 0 : frames[i];
    AA_FEED_BARRIER();
    f->head++;
    return 1;
}

void AaFeedTx(struct aa_feed *f, const volatile int32_t *pcm, uint32_t nframes, uint64_t end)
{
    struct aa_feed_tx *t;
    uint64_t sum[2] = {0, 0};
    uint32_t i;

    if (!f || !pcm || !nframes)
        return;
    for (i = 0; i < nframes; i++) {
        int32_t l = pcm[2u * i] / 65536, r = pcm[2u * i + 1u] / 65536;
        sum[0] += (uint64_t)((int64_t)l * l);
        sum[1] += (uint64_t)((int64_t)r * r);
    }
    t = &f->tx[f->tx_n % AA_FEED_TX_HISTORY];
    t->end = end;
    t->rms[0] = AaFeedSqrt(sum[0] / nframes);
    t->rms[1] = AaFeedSqrt(sum[1] / nframes);
    f->tx_n++;
    if (f->tx_n == 0xffffffffu)
        f->tx_n = AA_FEED_TX_HISTORY;
}

const struct aa_feed_block *AaFeedPeek(struct aa_feed *f)
{
    if (!f || !f->count)
        return 0;
    while (f->tail != f->head) {
        const struct aa_feed_block *b;
        AA_FEED_BARRIER();
        b = &f->slot[f->tail % f->count];
        if (b->gen == f->gen)
            return b;
        f->tail++; /* a block of an earlier stream */
    }
    return 0;
}

void AaFeedPop(struct aa_feed *f)
{
    if (f && f->tail != f->head) {
        AA_FEED_BARRIER();
        f->tail++;
    }
}
