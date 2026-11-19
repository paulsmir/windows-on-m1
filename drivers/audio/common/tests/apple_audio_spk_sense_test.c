/*
 * Host tests for SpkSenseRcpt v1 (sense stage 1, SENSE_CAPTURE_STAGE0.md sections 2-4): the per-chunk analysis
 * of the amps' V/I sense capture - per channel (L I, L V, R I, R V) mean, AC RMS, the 1 kHz fundamental
 * (exact DFT bin: 2400 frames = 50 periods at 48 kHz), the residual and THD+N = residual / fundamental, rail
 * hits, min/max, and 64 raw frames - in integer arithmetic (the driver computes it in the ADMAC DPC).
 * Synthetic signals with known answers: a clean sine with DC, a sine with 10 % third harmonic, a wrapped
 * (int16 overflow) sine, a clipped sine, near silence, a short chunk, four independent channels.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "apple_audio_spk_sense.h"

static int g_failures;
#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                            \
        }                                                                            \
    } while (0)

#define N AA_SENSE_CHUNK_FRAMES
#define PI 3.14159265358979323846

static int16_t g_buf[N * AA_SENSE_CHANNELS];

static int16_t Sat(double v, int wrap)
{
    long x = lround(v);
    if (wrap) /* int16 two's-complement wrap */
        return (int16_t)(uint16_t)(unsigned long)x;
    if (x > 32767)
        x = 32767;
    if (x < -32768)
        x = -32768;
    return (int16_t)x;
}

/* channel ch: dc + a * sin(2 pi 1k t + ph) + h3 * a * sin(3 x ...) + deterministic dither of +-dither LSB */
static void Fill(uint32_t ch, double dc, double a, double ph, double h3, int dither, int wrap)
{
    uint32_t n;
    uint32_t lcg = 12345u + ch;
    for (n = 0; n < N; n++) {
        double t = 2.0 * PI * 1000.0 * (double)n / 48000.0;
        double v = dc + a * sin(t + ph) + h3 * a * sin(3.0 * (t + ph));
        if (dither) {
            lcg = lcg * 1103515245u + 12345u;
            v += (double)((int)((lcg >> 16) % (2u * (uint32_t)dither + 1u)) - dither);
        }
        g_buf[n * AA_SENSE_CHANNELS + ch] = Sat(v, wrap);
    }
}

static int Near(uint32_t got, double want, double rel)
{
    return fabs((double)got - want) <= rel * want + 1.0;
}

static void TestCleanSine(void)
{
    struct aa_snr r;
    const struct aa_snr_chan *c;

    AaSnrReset(&r);
    CHECK(r.version == AA_SNR_VERSION && r.chunk_frames == N && r.chunks == 0);
    Fill(0, 5.0, 1000.0, 0.3, 0.0, 0, 0);
    Fill(1, -3.0, 208.0, 1.1, 0.0, 0, 0); /* the -40 dB V-channel peak of the stage-0 table */
    Fill(2, 0.0, 0.0, 0.0, 0.0, 1, 0);    /* noise only: +-1 LSB */
    Fill(3, 0.0, 30000.0, 2.0, 0.0, 0, 0);
    AaSnrChunk(&r, g_buf, N);
    CHECK(r.chunks == 1 && r.short_chunks == 0);
    c = &r.ch[0];
    CHECK(c->mean_q8 >= 5 * 256 - 8 && c->mean_q8 <= 5 * 256 + 8);
    CHECK(Near(c->fund_rms_q8, 1000.0 / sqrt(2.0) * 256.0, 0.002));
    CHECK(Near(c->ac_rms_q8, 1000.0 / sqrt(2.0) * 256.0, 0.002));
    CHECK(c->thdn_ppm < 1000u); /* quantisation only: ~0.3 LSB / 707 LSB */
    CHECK(c->min >= -996 && c->min <= -994 && c->max >= 1004 && c->max <= 1006);
    CHECK(c->rail_hits == 0);
    c = &r.ch[1];
    CHECK(Near(c->fund_rms_q8, 208.0 / sqrt(2.0) * 256.0, 0.003));
    CHECK(c->thdn_ppm < 5000u);
    c = &r.ch[2];
    CHECK(c->fund_rms_q8 < AA_SNR_FUND_MIN_Q8 && c->thdn_ppm == AA_SNR_THDN_NONE); /* no fundamental to judge */
    CHECK(c->ac_rms_q8 > 128u && c->ac_rms_q8 < 256u); /* uniform {-1,0,1}: 0.816 LSB rms */
    CHECK(c->ac_rms_q8_min == c->ac_rms_q8 && c->ac_rms_q8_max == c->ac_rms_q8);
    c = &r.ch[3];
    CHECK(Near(c->fund_rms_q8, 30000.0 / sqrt(2.0) * 256.0, 0.002) && c->thdn_ppm < 200u);
    /* raw frames: the first AA_SNR_RAW_FRAMES of the chunk, all four channels */
    CHECK(memcmp(r.raw, g_buf, sizeof(r.raw)) == 0);
    CHECK(sizeof(r.raw) == AA_SNR_RAW_FRAMES * AA_SENSE_CHANNELS * sizeof(int16_t));
}

static void TestHarmonicAndWrap(void)
{
    struct aa_snr r;

    AaSnrReset(&r);
    Fill(0, 0.0, 5000.0, 0.0, 0.10, 0, 0);    /* 10 % third harmonic */
    Fill(1, 0.0, 1.5 * 32767.0, 0.7, 0.0, 0, 1); /* wrapped: the "wrap model" */
    Fill(2, 0.0, 1.5 * 32767.0, 0.7, 0.0, 0, 0); /* clipped at the rails */
    Fill(3, 0.0, 1000.0, 0.0, 0.0, 0, 0);
    AaSnrChunk(&r, g_buf, N);
    CHECK(Near(r.ch[0].thdn_ppm, 100000.0, 0.01));
    CHECK(Near(r.ch[0].fund_rms_q8, 5000.0 / sqrt(2.0) * 256.0, 0.002));
    CHECK(r.ch[1].thdn_ppm > 500000u); /* > 50 %: the 1a' stop line */
    CHECK(r.ch[1].rail_hits == 0);      /* a wrap jumps across zero, it does not sit on a rail */
    CHECK(r.ch[2].rail_hits > 100u);    /* a clip does */
    CHECK(r.ch[2].thdn_ppm > 100000u && r.ch[2].thdn_ppm < 500000u);
    CHECK(r.ch[0].thdn_ppm_max == r.ch[0].thdn_ppm);
}

static void TestAccumulation(void)
{
    struct aa_snr r;
    uint32_t hits;

    AaSnrReset(&r);
    Fill(0, 0.0, 1000.0, 0.0, 0.0, 0, 0);
    Fill(1, 0.0, 1000.0, 0.0, 0.05, 0, 0);
    Fill(2, 0.0, 1.2 * 32767.0, 0.0, 0.0, 0, 0);
    Fill(3, 0.0, 0.0, 0.0, 0.0, 2, 0);
    AaSnrChunk(&r, g_buf, N);
    hits = r.ch[2].rail_hits;
    Fill(0, 0.0, 2000.0, 0.0, 0.0, 0, 0);
    Fill(1, 0.0, 1000.0, 0.0, 0.01, 0, 0); /* last chunk better than the first: the max keeps the first */
    Fill(3, 0.0, 0.0, 0.0, 0.0, 1, 0);
    AaSnrChunk(&r, g_buf, N);
    CHECK(r.chunks == 2);
    CHECK(Near(r.ch[0].fund_rms_q8, 2000.0 / sqrt(2.0) * 256.0, 0.002)); /* last chunk */
    CHECK(r.ch[0].min <= -1999 && r.ch[0].max >= 1999);                 /* over all chunks */
    CHECK(Near(r.ch[1].thdn_ppm, 10000.0, 0.02) && Near(r.ch[1].thdn_ppm_max, 50000.0, 0.01));
    CHECK(r.ch[2].rail_hits == 2u * hits);
    CHECK(r.ch[3].ac_rms_q8_max > r.ch[3].ac_rms_q8_min && r.ch[3].ac_rms_q8 == r.ch[3].ac_rms_q8_min);
    CHECK(r.ch[3].thdn_ppm_max == 0u); /* no chunk with a fundamental: nothing judged */
    /* A chunk of another length is counted, not analysed (no exact bin). */
    AaSnrChunk(&r, g_buf, N - 48u);
    CHECK(r.chunks == 2 && r.short_chunks == 1);
    AaSnrChunk(&r, NULL, N);
    CHECK(r.chunks == 2 && r.short_chunks == 2);
}

static void TestLayout(void)
{
    struct aa_snr r;

    CHECK(sizeof(struct aa_snr_chan) == 40u);
    CHECK(sizeof(struct aa_snr) == AA_SNR_BYTES);
    CHECK(AA_SNR_BYTES == 1020u && AA_SNR_BYTES % 4u == 0u);
    /* a read-back of 0xffffffff (the RXB slot mask 0) is a value, not "not read": read_ok says which were read */
    memset(&r, 0x5a, sizeof(r));
    AaSnrReset(&r);
    CHECK(r.read_ok[0] == 0u && r.read_ok[1] == 0u && r.read_ok[2] == 0u);
    CHECK((size_t)((const char *)&r.reg[0][0] - (const char *)&r) == 60u);
    CHECK((size_t)((const char *)&r.ch[0] - (const char *)&r) == 348u);
    CHECK((size_t)((const char *)&r.raw[0] - (const char *)&r) == 508u);
}

int main(void)
{
    TestCleanSine();
    TestHarmonicAndWrap();
    TestAccumulation();
    TestLayout();
    if (g_failures) {
        fprintf(stderr, "apple_audio_spk_sense_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_spk_sense_test: ok\n");
    return 0;
}
