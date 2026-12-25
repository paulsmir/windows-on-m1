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
    AaSnrChunk(&r, g_buf, N, 1);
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
    AaSnrChunk(&r, g_buf, N, 1);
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
    AaSnrChunk(&r, g_buf, N, 1);
    hits = r.ch[2].rail_hits;
    Fill(0, 0.0, 2000.0, 0.0, 0.0, 0, 0);
    Fill(1, 0.0, 1000.0, 0.0, 0.01, 0, 0); /* last chunk better than the first: the max keeps the first */
    Fill(3, 0.0, 0.0, 0.0, 0.0, 1, 0);
    AaSnrChunk(&r, g_buf, N, 1);
    CHECK(r.chunks == 2);
    CHECK(Near(r.ch[0].fund_rms_q8, 2000.0 / sqrt(2.0) * 256.0, 0.002)); /* last chunk */
    CHECK(r.ch[0].min <= -1999 && r.ch[0].max >= 1999);                 /* over all chunks */
    CHECK(Near(r.ch[1].thdn_ppm, 10000.0, 0.02) && Near(r.ch[1].thdn_ppm_max, 50000.0, 0.01));
    CHECK(r.ch[2].rail_hits == 2u * hits);
    CHECK(r.ch[3].ac_rms_q8_max > r.ch[3].ac_rms_q8_min && r.ch[3].ac_rms_q8 == r.ch[3].ac_rms_q8_min);
    CHECK(r.ch[3].thdn_ppm_max == 0u); /* no chunk with a fundamental: nothing judged */
    /* A chunk of another length is counted, not analysed (no exact bin). */
    AaSnrChunk(&r, g_buf, N - 48u, 1);
    CHECK(r.chunks == 2 && r.short_chunks == 1);
    AaSnrChunk(&r, NULL, N, 1);
    CHECK(r.chunks == 2 && r.short_chunks == 2);
}

/* v2 (after EXP2780): chunks tagged with the amplifier state; floor, rails and distortion from ACTIVE chunks only. */
static void TestActiveTagging(void)
{
    struct aa_snr r;
    uint32_t c;

    AaSnrReset(&r);
    /* an amps-off chunk with a transient on R I / R V (EXP2780: up to 507 / 212 LSB) */
    Fill(0, 0.0, 0.0, 0.0, 0.0, 1, 0);
    Fill(1, 0.0, 0.0, 0.0, 0.0, 1, 0);
    Fill(2, 0.0, 1.05 * 32767.0, 0.0, 0.0, 0, 0); /* clips: rail hits */
    Fill(3, 0.0, 212.0, 0.4, 0.5, 0, 0);
    AaSnrChunk(&r, g_buf, N, 0);
    CHECK(r.chunks == 1u && r.active_chunks == 0u && r.other_chunks == 1u);
    CHECK(r.ch[2].rail_hits > 0u && r.act[2].rail_hits == 0u);
    CHECK(r.act[3].ac_rms_q8_max == 0u && r.act[3].ac_rms_q8_min == 0xffffffffu);
    CHECK(r.thd_ppm[0] == AA_SNR_THDN_NONE && r.thd_ppm[1] == AA_SNR_THDN_NONE); /* nothing ACTIVE yet */
    /* two ACTIVE chunks of noise only */
    for (c = 0; c < 4u; c++)
        Fill(c, 0.0, 0.0, 0.0, 0.0, 2, 0);
    AaSnrChunk(&r, g_buf, N, 1);
    AaSnrChunk(&r, g_buf, N, 1);
    CHECK(r.chunks == 3u && r.active_chunks == 2u && r.other_chunks == 1u);
    for (c = 0; c < 4u; c++) {
        CHECK(r.act[c].ac_rms_q8_max < 2u * 256u && r.act[c].ac_rms_q8_min <= r.act[c].ac_rms_q8_max);
        CHECK(r.act[c].rail_hits == 0u && r.act[c].thdn_ppm_max == 0u);
    }
    CHECK(r.ch[3].ac_rms_q8_max > 100u * 256u); /* the all-chunk value still shows the transient */
    CHECK(r.ch[2].rail_hits > 0u);
}

/* v2: harmonic distortion of the V channels, harmonics 2..10 of 1 kHz by exact bins, power-averaged over the ACTIVE
 * chunks; the broadband residual stays beside it (noise-limited, EXP2780). */
static void FillH(uint32_t ch, double a, const double *h, int dither, int wrap)
{
    uint32_t n, k;
    uint32_t lcg = 777u + ch;
    for (n = 0; n < N; n++) {
        double t = 2.0 * PI * 1000.0 * (double)n / 48000.0, v = a * sin(t + 0.3);
        for (k = 2; k <= 10u; k++)
            v += h[k] * a * sin((double)k * (t + 0.3));
        if (dither) {
            lcg = lcg * 1103515245u + 12345u;
            v += (double)((int)((lcg >> 16) % (2u * (uint32_t)dither + 1u)) - dither);
        }
        g_buf[n * AA_SENSE_CHANNELS + ch] = Sat(v, wrap);
    }
}

static void TestHarmonics(void)
{
    static const double none[11] = {0}, odd[11] = {0, 0, 0, 0.03, 0, 0.02, 0, 0, 0, 0, 0.01};
    struct aa_snr r;
    uint32_t i;
    double fund;

    AaSnrReset(&r);
    CHECK(r.v_ch[0] == 1u && r.v_ch[1] == 3u); /* speakersafetyd vs_chan of the two speakers */
    for (i = 0; i < 40u; i++) {
        FillH(0, 150.0, none, 8, 0);      /* L I */
        FillH(1, 5000.0, odd, 0, 0);      /* L V: 3 % h3, 2 % h5, 1 % h10 */
        FillH(2, 120.0, none, 8, 0);      /* R I */
        FillH(3, 208.6, none, 8, 0);      /* R V: -40 dB peak, noise +-8 LSB (EXP2780 floor ~ 4.9..8.7 LSB rms) */
        AaSnrChunk(&r, g_buf, N, 1);
    }
    CHECK(r.active_chunks == 40u);
    CHECK(Near(r.thd_ppm[0], 1e6 * sqrt(0.03 * 0.03 + 0.02 * 0.02 + 0.01 * 0.01), 0.01));
    CHECK(r.thd_ppm[1] < 10000u); /* clean at -40 dB through the noise: < 1 % (broadband reads ~3 %) */
    CHECK(r.ch[3].thdn_ppm > r.thd_ppm[1]);
    /* per-harmonic energies; the fundamental's average rms from its energy sum */
    fund = sqrt((double)r.fund_e[1] / (40.0 * N));
    CHECK(fabs(fund - 5000.0 / sqrt(2.0)) < 5.0);
    CHECK(fabs(sqrt((double)r.harm_e[0][3 - 2] / (double)r.fund_e[1]) - 0.03) < 0.0005);
    CHECK(fabs(sqrt((double)r.harm_e[0][5 - 2] / (double)r.fund_e[1]) - 0.02) < 0.0005);
    CHECK(fabs(sqrt((double)r.fund_e[3] / (40.0 * N)) - 208.6 / sqrt(2.0)) < 1.0);
    CHECK(fabs(sqrt((double)r.fund_e[0] / (40.0 * N)) - 150.0 / sqrt(2.0)) < 1.0); /* I channels: fundamental only */
    /* a wrapped V channel (int16 overflow): far above the 30 % stop line of 1a' */
    AaSnrReset(&r);
    for (i = 0; i < 4u; i++) {
        FillH(1, 1.5 * 32767.0, none, 0, 1);
        FillH(3, 1000.0, none, 0, 0);
        AaSnrChunk(&r, g_buf, N, 1);
    }
    CHECK(r.thd_ppm[0] > 300000u && r.thd_ppm[1] < 2000u);
    /* the voltage channels follow the machine table */
    AaSnrReset(&r);
    AaSnrSetVoltageChannels(&r, 0u, 2u);
    CHECK(r.v_ch[0] == 0u && r.v_ch[1] == 2u);
    AaSnrSetVoltageChannels(&r, 4u, 2u); /* out of range: unchanged */
    CHECK(r.v_ch[0] == 0u && r.v_ch[1] == 2u);
}

/* v3: the silent waveform check.  A receive-word error of the amp (a shifted or doubled word) sits BEFORE its digital
 * volume, so its shape is the same at the lowest volume step, where nothing is audible.  There the fundamental is
 * ~0.35 LSB peak under ~8 LSB rms of noise (EXP2780): only phase-coherent sums show it.  Chunks alternate between two
 * banks; half the difference of the two bank means is the noise of the result, measured in the same run. */
static double Gauss(uint32_t *s)
{
    double u, v;
    *s = *s * 1664525u + 1013904223u;
    u = ((double)(*s >> 8) + 1.0) / 16777217.0;
    *s = *s * 1664525u + 1013904223u;
    v = (double)(*s >> 8) / 16777216.0;
    return sqrt(-2.0 * log(u)) * cos(2.0 * PI * v);
}

enum { M_CLEAN, M_LATE, M_EARLY, M_NONE };

static double Model(double x, int m) /* what the amp decodes from a word x (1.0 = full scale) */
{
    if (m == M_LATE) { /* one bit late: doubled, wrapped */
        x *= 2.0;
        return x >= 1.0 ? x - 2.0 : x < -1.0 ? x + 2.0 : x;
    }
    return m == M_EARLY ? x / 2.0 : m == M_NONE ? 0.0 : x;
}

static void CohRun(struct aa_snr *r, uint32_t chunks, int left, int right)
{
    uint32_t i, n, c, seed = 99u;
    for (i = 0; i < chunks; i++) {
        for (n = 0; n < N; n++) {
            double x = 0.985 * sin(2.0 * PI * (double)(n % 48u) / 48.0 + 0.7);
            for (c = 0; c < 4u; c++)
                g_buf[n * AA_SENSE_CHANNELS + c] =
                    Sat(0.356 * Model(x, c < 2u ? left : right) + 8.0 * Gauss(&seed), 0);
        }
        AaSnrChunk(r, g_buf, N, 1);
    }
}

/* LSB peak of one coherent sum pair, and its noise. */
static double CohAmp(const struct aa_snr *r, const int64_t a[2], const int64_t b[2], double *noise)
{
    double k = 2.0 / N / 256.0, i0 = k * (double)a[0] / r->coh_chunks[0], q0 = k * (double)a[1] / r->coh_chunks[0];
    double i1 = k * (double)b[0] / r->coh_chunks[1], q1 = k * (double)b[1] / r->coh_chunks[1];
    if (noise)
        *noise = hypot(i0 - i1, q0 - q1) / 2.0;
    return hypot(i0 + i1, q0 + q1) / 2.0;
}

static double CohHarm(const struct aa_snr *r, uint32_t v)
{
    double e = 0.0, a;
    uint32_t h;
    for (h = 0; h < AA_SNR_HARMONICS - 1u; h++) {
        a = CohAmp(r, r->coh_h[0][v][h], r->coh_h[1][v][h], NULL);
        e += a * a;
    }
    return sqrt(e);
}

static void TestCoherentSilentCheck(void)
{
    static struct aa_snr r;
    double noise, f;

    AaSnrReset(&r);
    CohRun(&r, 1200u, M_CLEAN, M_LATE); /* 60 s */
    CHECK(r.coh_chunks[0] == 600u && r.coh_chunks[1] == 600u);
    CHECK(r.thd_ppm[0] == AA_SNR_THDN_NONE); /* the energy sums cannot judge at this level */
    f = CohAmp(&r, r.coh_f[0][1], r.coh_f[1][1], &noise);
    CHECK(fabs(f - 0.985 * 0.356) < 0.03 && noise < 0.03);
    CHECK(CohHarm(&r, 0) < 0.3 * f); /* clean */
    f = CohAmp(&r, r.coh_f[0][3], r.coh_f[1][3], NULL);
    CHECK(f < 0.12 && CohHarm(&r, 1) > 1.5 * f && CohHarm(&r, 1) > 0.1); /* the doubled, wrapped word */
    f = CohAmp(&r, r.coh_f[0][0], r.coh_f[1][0], NULL); /* the current channels: fundamental */
    CHECK(fabs(f - 0.985 * 0.356) < 0.03);
    AaSnrCoherentReset(&r); /* a new capture: a new phase */
    CHECK(r.coh_chunks[0] == 0u && r.coh_chunks[1] == 0u && r.coh_f[0][1][0] == 0 && r.coh_h[1][1][8][1] == 0);
    CHECK(r.chunks == 1200u); /* the rest of the receipt stays */
    CohRun(&r, 1200u, M_EARLY, M_NONE);
    f = CohAmp(&r, r.coh_f[0][1], r.coh_f[1][1], NULL);
    CHECK(fabs(f - 0.985 * 0.178) < 0.03);
    CHECK(CohAmp(&r, r.coh_f[0][3], r.coh_f[1][3], NULL) < 0.03);
    /* amps-off chunks do not enter the sums */
    AaSnrChunk(&r, g_buf, N, 0);
    CHECK(r.coh_chunks[0] + r.coh_chunks[1] == 1200u);
}

static void TestLayout(void)
{
    struct aa_snr r;

    CHECK(sizeof(struct aa_snr_chan) == 40u);
    CHECK(sizeof(struct aa_snr) == AA_SNR_BYTES);
    CHECK(AA_SNR_VERSION == 3u && AA_SNR_BYTES == 2000u && AA_SNR_BYTES % 8u == 0u);
    CHECK((size_t)((const char *)&r.active_chunks - (const char *)&r) == 1020u);
    CHECK((size_t)((const char *)&r.act[0] - (const char *)&r) == 1028u);
    CHECK((size_t)((const char *)&r.thd_ppm[0] - (const char *)&r) == 1092u);
    CHECK((size_t)((const char *)&r.v_ch[0] - (const char *)&r) == 1108u);
    CHECK((size_t)((const char *)&r.fund_e[0] - (const char *)&r) == 1112u);
    CHECK((size_t)((const char *)&r.harm_e[0][0] - (const char *)&r) == 1144u);
    CHECK((size_t)((const char *)&r.coh_chunks[0] - (const char *)&r) == 1288u); /* v3 appends: v2 offsets unchanged */
    CHECK((size_t)((const char *)&r.coh_f[0][0][0] - (const char *)&r) == 1296u);
    CHECK((size_t)((const char *)&r.coh_h[0][0][0][0] - (const char *)&r) == 1424u);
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
    TestActiveTagging();
    TestHarmonics();
    TestCoherentSilentCheck();
    TestLayout();
    if (g_failures) {
        fprintf(stderr, "apple_audio_spk_sense_test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("apple_audio_spk_sense_test: ok\n");
    return 0;
}
