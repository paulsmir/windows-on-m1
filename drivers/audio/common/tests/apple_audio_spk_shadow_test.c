/*
 * Host tests for SpkShadowRcpt v1: the protection model run as a SHADOW on the captured V/I sense chunks.  It has its
 * own sp_ctx, is fed by the sense DPC and only writes a receipt - nothing it computes reaches the amplifiers.
 *   - silence with the EXP2780 noise floor: no fault, temperatures fall from the worst-case start;
 *   - a known V/I pair: average power, coil warming and the gain limit against a float model of the same equations;
 *   - reversed current (a swapped channel or a wrong slot): the negative-power fault is seen and counted, the shadow
 *     restarts, the run goes on;
 *   - the amps-off chunks (EXP2780: right channels up to 507 / 212 LSB): no fault, counted separately;
 *   - a machine without protection parameters: nothing runs.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apple_audio_machine.h"
#include "apple_audio_spk_shadow.h"

static int g_failures;
#define CHECK(cond)                                                                  \
    do {                                                                             \
        if (!(cond)) {                                                               \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                            \
        }                                                                            \
    } while (0)

#define N AA_SENSE_CHUNK_FRAMES
#define CHUNK_TICKS 500000ull /* 50 ms */
static int16_t g_buf[N * AA_SENSE_CHANNELS];
static uint32_t g_lcg = 7u;

static int Noise(int d)
{
    g_lcg = g_lcg * 1103515245u + 12345u;
    return (int)((g_lcg >> 16) % (2u * (uint32_t)d + 1u)) - d;
}

/* V in volts peak and I = V / ohm (ohm < 0: reversed) on both speakers, 1 kHz, plus the measured noise */
static void Fill(double vpk, double ohm, int noise)
{
    uint32_t n;
    for (n = 0; n < N; n++) {
        double s = vpk * sin(2.0 * 3.14159265358979 * 1000.0 * n / 48000.0);
        int v = (int)lround(s * 32768.0 / 14.0), i = (int)lround(s / ohm * 32768.0 / 3.75);
        g_buf[4u * n + 0u] = (int16_t)(i + Noise(noise));
        g_buf[4u * n + 1u] = (int16_t)(v + Noise(noise));
        g_buf[4u * n + 2u] = (int16_t)(i + Noise(noise));
        g_buf[4u * n + 3u] = (int16_t)(v + Noise(noise));
    }
}

static uint64_t Run(struct aa_shd *s, struct aa_shd_rcpt *r, uint32_t chunks, uint64_t now, int active)
{
    while (chunks--) {
        now += CHUNK_TICKS;
        AaShdChunk(s, r, g_buf, N, active, now);
    }
    return now;
}

int main(void)
{
    const struct aa_machine *m = AaMachineFind("j313", 4);
    static struct aa_shd s;
    struct aa_shd_rcpt r;
    uint64_t now = 1000000ull;
    double coil, mag, p, ac, am;
    uint32_t i;

    memset(&r, 0, sizeof(r)); /* the driver zeroes its context at AddDevice */
    CHECK(m && m->protection);
    CHECK(sizeof(r) == AA_SHD_BYTES && AA_SHD_BYTES % 4u == 0u);

    /* 1. silence at the measured noise floor, 60 s: worst-case start, cooling, no fault */
    AaShdStart(&s, &r, m->protection, now);
    CHECK(r.version == AA_SHD_VERSION && r.starts == 1u && r.chunks == 0u);
    CHECK(r.spk[0].coil_mdeg == 120000 && r.spk[1].coil_mdeg == 120000); /* t_limit: worst case, never cold */
    Fill(0.0, 4.9, 15);
    now = Run(&s, &r, 1200u, now, 1);
    CHECK(r.chunks == 1200u && r.active_chunks == 1200u && r.faults == 0u && r.last_fault == 0u);
    CHECK(r.spk[0].coil_mdeg < 90000 && r.spk[0].coil_mdeg >= 50000);
    CHECK(r.spk[0].coil_max_mdeg == 120000);
    CHECK(r.spk[0].gain_min_cdb < -1000 && r.spk[0].gain_cdb == 0); /* attenuated while hot, open when cool */
    CHECK(r.spk[0].power_uw > -500 && r.spk[0].power_uw < 500);

    /* 2. 2.0 V rms into 4.9 ohm for 10 s against a float model of the same equations */
    p = 4.0 / 4.9;
    coil = r.spk[0].coil_mdeg / 1000.0;
    mag = r.spk[0].magnet_mdeg / 1000.0;
    ac = 1.0 / (48000.0 * 2.4 + 1.0);
    am = 1.0 / (48000.0 * 80.0 + 1.0);
    for (i = 0; i < 200u * N; i++) {
        coil += ac * (mag + p * 29.0 - coil);
        mag += am * (50.0 + p * 36.0 - mag);
    }
    Fill(2.0 * sqrt(2.0), 4.9, 0);
    now = Run(&s, &r, 200u, now, 1);
    CHECK(abs(r.spk[0].power_uw - (int32_t)(p * 1e6)) < 3000);
    CHECK(fabs(r.spk[0].coil_mdeg / 1000.0 - coil) < 0.3);
    CHECK(fabs(r.spk[1].magnet_mdeg / 1000.0 - mag) < 0.3);
    CHECK(r.faults == 0u);

    /* 3. reversed current: seen as a fault, counted, the shadow restarts from the worst case and goes on */
    Fill(2.0 * sqrt(2.0), -4.9, 0);
    now = Run(&s, &r, 3u, now, 1);
    CHECK(r.faults == 3u && r.last_fault == SP_FAULT_NEGATIVE_POWER);
    Fill(0.0, 4.9, 15);
    now = Run(&s, &r, 2u, now, 1);
    CHECK(r.faults == 3u && r.chunks == 1200u + 200u + 3u + 2u);

    /* 4. amps-off chunks with the EXP2780 transients on the right channels: counted apart, no fault */
    AaShdStart(&s, &r, m->protection, now);
    CHECK(r.starts == 2u && r.faults == 0u && r.chunks == 0u);
    Fill(0.0, 4.9, 15);
    g_buf[4u * 100u + 2u] = 507;
    g_buf[4u * 100u + 3u] = 212;
    now = Run(&s, &r, 5u, now, 0);
    CHECK(r.active_chunks == 0u && r.chunks == 5u && r.faults == 0u);

    /* 5. no parameters, a wrong chunk length: nothing runs, nothing crashes */
    AaShdStart(&s, &r, NULL, now);
    AaShdChunk(&s, &r, g_buf, N, 1, now + CHUNK_TICKS);
    CHECK(r.chunks == 0u && r.last_fault == SP_FAULT_BAD_PARAMS);
    AaShdStart(&s, &r, m->protection, now);
    AaShdChunk(&s, &r, g_buf, N - 1u, 1, now + CHUNK_TICKS);
    AaShdChunk(&s, &r, NULL, N, 1, now + CHUNK_TICKS);
    CHECK(r.chunks == 0u && r.short_chunks == 2u && r.faults == 0u);
    if (g_failures)
        return 1;
    printf("apple_audio_spk_shadow_test: ok\n");
    return 0;
}
