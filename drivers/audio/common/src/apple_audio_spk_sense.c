/* SpkSenseRcpt v1 analysis; see apple_audio_spk_sense.h. */
#include "apple_audio_spk_sense.h"

/* round(2^30 x cos(2 pi n / 48)): 48 samples per 1 kHz period at 48 kHz.  sin(n) = cos(n - 12) = cos((n + 36) % 48). */
static const int32_t kCos48[48] = {
    1073741824, 1064555814, 1037154959, 992008094, 929887697, 851856663,
    759250125, 653652607, 536870912, 410903207, 277904834, 140151432,
    0, -140151432, -277904834, -410903207, -536870912, -653652607,
    -759250125, -851856663, -929887697, -992008094, -1037154959, -1064555814,
    -1073741824, -1064555814, -1037154959, -992008094, -929887697, -851856663,
    -759250125, -653652607, -536870912, -410903207, -277904834, -140151432,
    0, 140151432, 277904834, 410903207, 536870912, 653652607,
    759250125, 851856663, 929887697, 992008094, 1037154959, 1064555814,
};

typedef char aa_snr_size_check[(sizeof(struct aa_snr) == AA_SNR_BYTES && sizeof(struct aa_snr_chan) == 40u) ? 1 : -1];
typedef char aa_snr_v1_prefix_check[(AA_SNR_V1_BYTES == 1020u) ? 1 : -1]; /* v1 offsets unchanged */
typedef char aa_snr_v2_prefix_check[(AA_SNR_V2_BYTES == 1288u) ? 1 : -1]; /* v2 offsets unchanged */
typedef char aa_snr_v3_prefix_check[(AA_SNR_V3_BYTES == 2000u) ? 1 : -1]; /* v3 offsets unchanged */
typedef char aa_ring_size_check[(sizeof(struct aa_ring) == AA_RING_BYTES) ? 1 : -1];
typedef char aa_snr_bin_check[(AA_SENSE_CHUNK_FRAMES % 48u == 0u) ? 1 : -1]; /* whole 1 kHz periods */

static uint64_t ISqrt(uint64_t v)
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
    return r;
}

static uint32_t Clamp32(uint64_t v)
{
    return v > 0xfffffffeull ? 0xfffffffeu : (uint32_t)v;
}

/* sqrt(num / den) x 10^6 with num, den < 2^62. */
static uint32_t RatioPpm(uint64_t num, uint64_t den)
{
    uint32_t k = 0;
    uint64_t q;

    if (!den)
        return AA_SNR_THDN_NONE;
    while (k < 62u && (num << (k + 2u)) >> (k + 2u) == num && (num << (k + 2u)) < (1ull << 62))
        k += 2u;
    q = (num << k) / den;
    return Clamp32((ISqrt(q) * 1000000ull) >> (k / 2u));
}

static int64_t RoundDiv(int64_t a, int64_t b)
{
    return a >= 0 ? (a + b / 2) / b : -((-a + b / 2) / b);
}

/* The start values of what is not zero before the first chunk. */
static void Extremes(struct aa_snr *r)
{
    uint32_t i;

    for (i = 0; i < AA_SENSE_CHANNELS; i++) {
        r->ch[i].min = 32767;
        r->ch[i].max = -32768;
        r->ch[i].ac_rms_q8_min = 0xffffffffu;
        r->ch[i].thdn_ppm = AA_SNR_THDN_NONE;
        r->act[i].ac_rms_q8_min = 0xffffffffu;
    }
    r->thd_ppm[0] = r->thd_ppm[1] = AA_SNR_THDN_NONE;
}

void AaSnrReset(struct aa_snr *r)
{
    uint32_t i, p;

    if (!r)
        return;
    {
        unsigned char *b = (unsigned char *)r;
        for (i = 0; i < sizeof(*r); i++)
            b[i] = 0;
    }
    r->version = AA_SNR_VERSION;
    r->bytes = AA_SNR_BYTES;
    r->chunk_frames = AA_SENSE_CHUNK_FRAMES;
    for (p = 0; p < AA_SNR_POINTS; p++)
        for (i = 0; i < AA_SNR_REGS; i++)
            r->reg[p][i] = AA_SNR_NOT_READ;
    Extremes(r);
    r->v_ch[0] = 1u;
    r->v_ch[1] = 3u;
}

static void Zero(void *p, uint32_t bytes)
{
    unsigned char *b = (unsigned char *)p;
    while (bytes--)
        *b++ = 0;
}

void AaSnrCaptureReset(struct aa_snr *r)
{
    if (!r)
        return;
    r->chunks = r->short_chunks = r->elapsed_us = r->max_gap_us = 0;
    r->active_chunks = r->other_chunks = 0;
    Zero(r->ch, sizeof(r->ch));
    Zero(r->raw, sizeof(r->raw));
    Zero(r->act, sizeof(r->act));
    Zero(r->fund_e, sizeof(r->fund_e));
    Zero(r->harm_e, sizeof(r->harm_e));
    Zero(r->coh_chunks, sizeof(r->coh_chunks));
    Zero(r->coh_f, sizeof(r->coh_f));
    Zero(r->coh_h, sizeof(r->coh_h));
    Zero(r->coh_i, sizeof(r->coh_i));
    Extremes(r);
}

void AaRingReset(struct aa_ring *g, uint32_t ring_frames, uint32_t left, uint32_t right)
{
    if (!g)
        return;
    Zero(g, sizeof(*g));
    g->version = AA_RING_VERSION;
    g->bytes = AA_RING_BYTES;
    g->chunk_frames = AA_SENSE_CHUNK_FRAMES;
    if (left >= AA_SENSE_CHANNELS || right >= AA_SENSE_CHANNELS)
        return;
    g->frames = ring_frames <= AA_RING_FRAMES_MAX ? ring_frames : 0;
    g->v_ch[0] = (uint8_t)left;
    g->v_ch[1] = (uint8_t)right;
}

void AaRingChunk(struct aa_ring *g, const int16_t *f, uint32_t nframes, int active)
{
    uint32_t bank, laps, pos, i;

    if (!g)
        return;
    bank = (g->chunks / AA_RING_BANK_CHUNKS) & 1u;
    pos = g->frames ? (uint32_t)((uint64_t)g->chunks * AA_SENSE_CHUNK_FRAMES % g->frames) : 0;
    g->chunks++;
    if (!f || nframes != AA_SENSE_CHUNK_FRAMES) {
        g->short_chunks++;
        return;
    }
    if (!active || !g->frames)
        return;
    /* one chunk adds at most `laps` words to a place; 65535 words of 32768 LSB fit the sum */
    laps = (AA_SENSE_CHUNK_FRAMES + g->frames - 1u) / g->frames;
    for (i = 0; i < g->frames; i++)
        if ((uint32_t)g->n[bank][i] + laps > 65535u)
            return;
    for (i = 0; i < AA_SENSE_CHUNK_FRAMES; i++) {
        g->n[bank][pos]++;
        g->sum[bank][0][pos] += f[i * AA_SENSE_CHANNELS + g->v_ch[0]];
        g->sum[bank][1][pos] += f[i * AA_SENSE_CHANNELS + g->v_ch[1]];
        if (++pos == g->frames)
            pos = 0;
    }
    g->added++;
}

void AaSnrSetVoltageChannels(struct aa_snr *r, uint32_t left, uint32_t right)
{
    if (!r || left >= AA_SENSE_CHANNELS || right >= AA_SENSE_CHANNELS || left == right)
        return;
    r->v_ch[0] = (uint8_t)left;
    r->v_ch[1] = (uint8_t)right;
}

/* A Q30 sum in LSB x 256, added to a coherent sum: < 2^35 per chunk. */
static void CohAdd(int64_t acc[2], int64_t ci, int64_t si)
{
    acc[0] += RoundDiv(ci, 1ll << 22);
    acc[1] += RoundDiv(si, 1ll << 22);
}

/* The chunk's 50 periods of channel ch on top of each other.  Every harmonic of 1 kHz repeats after 48 frames, so its
 * sums over the folded period equal those over the chunk to the last bit, at 48 products instead of 2400: the harmonics
 * of all four channels cost the DPC less than those of the two V channels did in v3. */
static void Fold(const int16_t *f, uint32_t ch, int32_t period[48])
{
    uint32_t n, k;

    for (k = 0; k < 48u; k++)
        period[k] = 0;
    for (n = 0, k = 0; n < AA_SENSE_CHUNK_FRAMES; n++) {
        period[k] += f[n * AA_SENSE_CHANNELS + ch]; /* < 2^21 */
        if (++k == 48u)
            k = 0;
    }
}

/* Energy of harmonic h (1..10) of 1 kHz in a folded chunk: 2 (I^2 + Q^2) / N, exact bin; its cosine and sine sums go
 * into the coherent accumulator. */
static uint64_t BinEnergy(const int32_t period[48], uint32_t h, int64_t acc[2])
{
    int64_t ci = 0, si = 0, i_amp, q_amp;
    uint32_t n, k = 0;

    for (n = 0; n < 48u; n++) {
        ci += (int64_t)period[n] * kCos48[k];
        si += (int64_t)period[n] * kCos48[(k + 36u) % 48u];
        k += h;
        if (k >= 48u)
            k -= 48u;
    }
    CohAdd(acc, ci, si);
    i_amp = RoundDiv(ci, 1ll << 30);
    q_amp = RoundDiv(si, 1ll << 30);
    return (2u * ((uint64_t)(i_amp * i_amp) + (uint64_t)(q_amp * q_amp))) / (uint64_t)AA_SENSE_CHUNK_FRAMES;
}

void AaSnrChunk(struct aa_snr *r, const int16_t *f, uint32_t nframes, int active)
{
    const int64_t n_frames = (int64_t)AA_SENSE_CHUNK_FRAMES;
    uint32_t ch, n, k, v, h, bank;
    int32_t period[48];

    if (!r)
        return;
    if (!f || nframes != AA_SENSE_CHUNK_FRAMES) {
        r->short_chunks++;
        return;
    }
    bank = r->coh_chunks[0] > r->coh_chunks[1] ? 1u : 0u;
    for (ch = 0; ch < AA_SENSE_CHANNELS; ch++) {
        struct aa_snr_chan *c = &r->ch[ch];
        int64_t sum = 0, ci = 0, si = 0, i_amp, q_amp;
        uint64_t sq = 0, e_ac, e_f, e_res;
        int16_t mn = 32767, mx = -32768;
        uint32_t rails = 0;

        for (n = 0, k = 0; n < AA_SENSE_CHUNK_FRAMES; n++) {
            int32_t x = f[n * AA_SENSE_CHANNELS + ch];
            sum += x;
            sq += (uint64_t)((int64_t)x * x);
            ci += (int64_t)x * kCos48[k];
            si += (int64_t)x * kCos48[(k + 36u) % 48u];
            if (x < mn)
                mn = (int16_t)x;
            if (x > mx)
                mx = (int16_t)x;
            if (x >= 32767 || x <= -32767)
                rails++;
            if (++k == 48u)
                k = 0;
        }
        /* |sum| < 2^27, sq < 2^42, |ci|, |si| < 2^57: no overflow. */
        e_ac = (sq * (uint64_t)n_frames - (uint64_t)(sum * sum)) / (uint64_t)n_frames; /* sum of (x - mean)^2 */
        i_amp = RoundDiv(ci, 1ll << 30);
        q_amp = RoundDiv(si, 1ll << 30);
        e_f = (2u * ((uint64_t)(i_amp * i_amp) + (uint64_t)(q_amp * q_amp))) / (uint64_t)n_frames;
        e_res = e_ac > e_f ? e_ac - e_f : 0;
        c->mean_q8 = (int32_t)RoundDiv(sum * 256, n_frames);
        c->ac_rms_q8 = Clamp32(ISqrt(e_ac * 65536u / (uint64_t)n_frames));
        c->fund_rms_q8 = Clamp32(ISqrt(e_f * 65536u / (uint64_t)n_frames));
        c->resid_rms_q8 = Clamp32(ISqrt(e_res * 65536u / (uint64_t)n_frames));
        if (c->fund_rms_q8 >= AA_SNR_FUND_MIN_Q8) {
            c->thdn_ppm = RatioPpm(e_res, e_f);
            if (c->thdn_ppm > c->thdn_ppm_max)
                c->thdn_ppm_max = c->thdn_ppm;
        } else {
            c->thdn_ppm = AA_SNR_THDN_NONE;
        }
        if (c->ac_rms_q8 < c->ac_rms_q8_min)
            c->ac_rms_q8_min = c->ac_rms_q8;
        if (c->ac_rms_q8 > c->ac_rms_q8_max)
            c->ac_rms_q8_max = c->ac_rms_q8;
        if (mn < c->min)
            c->min = mn;
        if (mx > c->max)
            c->max = mx;
        c->rail_hits += rails;
        if (active) {
            struct aa_snr_act *t = &r->act[ch];
            if (c->ac_rms_q8 < t->ac_rms_q8_min)
                t->ac_rms_q8_min = c->ac_rms_q8;
            if (c->ac_rms_q8 > t->ac_rms_q8_max)
                t->ac_rms_q8_max = c->ac_rms_q8;
            t->rail_hits += rails;
            if (c->thdn_ppm != AA_SNR_THDN_NONE && c->thdn_ppm > t->thdn_ppm_max)
                t->thdn_ppm_max = c->thdn_ppm;
            r->fund_e[ch] += e_f;
            CohAdd(r->coh_f[bank][ch], ci, si);
        }
    }
    if (active) {
        r->active_chunks++;
        r->coh_chunks[bank]++;
        for (v = 0; v < 2u; v++) {
            uint64_t sum = 0;
            Fold(f, r->v_ch[v], period);
            for (h = 2; h <= AA_SNR_HARMONICS; h++) {
                r->harm_e[v][h - 2u] += BinEnergy(period, h, r->coh_h[bank][v][h - 2u]);
                sum += r->harm_e[v][h - 2u];
            }
            /* the average fundamental of the ACTIVE chunks at least 1 LSB rms: E >= N x active x (1/1)^2 */
            r->thd_ppm[v] = r->fund_e[r->v_ch[v]] >= (uint64_t)AA_SENSE_CHUNK_FRAMES * r->active_chunks
                                ? RatioPpm(sum, r->fund_e[r->v_ch[v]]) : AA_SNR_THDN_NONE;
        }
        for (ch = 0, v = 0; ch < AA_SENSE_CHANNELS; ch++) {
            if (ch == r->v_ch[0] || ch == r->v_ch[1])
                continue;
            Fold(f, ch, period);
            for (h = 2; h <= AA_SNR_HARMONICS; h++)
                (void)BinEnergy(period, h, r->coh_i[bank][v][h - 2u]);
            v++; /* two channels are V and differ (AaSnrSetVoltageChannels), so two are left */
        }
    } else {
        r->other_chunks++;
    }
    for (n = 0; n < AA_SNR_RAW_FRAMES * AA_SENSE_CHANNELS; n++)
        r->raw[n] = f[n];
    r->chunks++;
}

int AaSnrRegAddr(uint32_t id, uint32_t sense_cluster, uint32_t hp_port, uint32_t admac_ch, uint32_t irq_index,
                 uint8_t *block, uint8_t *unit, uint32_t *offset)
{
    static const uint32_t cl_off[] = {
        AA_MCA_REG_STATUS, AA_MCA_REG_MCLK_CONF, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_REG_SYNCGEN_MCLK_SEL,
        AA_MCA_REG_SYNCGEN_HI_PERIOD, AA_MCA_REG_SYNCGEN_LO_PERIOD, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF,
        AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART, AA_MCA_RX_OFF + AA_MCA_SERDES_STATUS,
        AA_MCA_RX_OFF + AA_MCA_RX_SERDES_PORT, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF,
        AA_MCA_RX_OFF + AA_MCA_RX_SERDES_BITSTART, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK,
        AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 4u,
    };

    if (!block || !unit || !offset)
        return -1;
    if (id <= AA_SNR_R_RX_MASK1) {
        *block = AA_BLOCK_MCA_CLUSTER;
        *unit = (uint8_t)sense_cluster;
        *offset = cl_off[id];
        return 0;
    }
    switch (id) {
    case AA_SNR_R_HP_ENABLES:
    case AA_SNR_R_HP_CLOCK_SEL:
    case AA_SNR_R_HP_DATA_SEL:
        *block = AA_BLOCK_MCA_CLUSTER;
        *unit = (uint8_t)hp_port;
        *offset = AA_MCA_REG_PORT_ENABLES + 4u * (id - AA_SNR_R_HP_ENABLES);
        return 0;
    case AA_SNR_R_SW_B:
        *block = AA_BLOCK_MCA_SWITCH;
        *unit = (uint8_t)sense_cluster;
        *offset = sense_cluster * AA_MCA_SWITCH_STRIDE + 0x4000u;
        return 0;
    default:
        break;
    }
    *block = AA_BLOCK_ADMAC;
    *unit = 0;
    switch (id) {
    case AA_SNR_R_AD_CHAN_CTL: *offset = AA_ADMAC_REG_CHAN_CTL(admac_ch); return 0;
    case AA_SNR_R_AD_CARVEOUT: *offset = AA_ADMAC_REG_CARVEOUT(admac_ch); return 0;
    case AA_SNR_R_AD_BUS_WIDTH: *offset = AA_ADMAC_REG_BUS_WIDTH(admac_ch); return 0;
    case AA_SNR_R_AD_FIFOCTL: *offset = AA_ADMAC_REG_FIFOCTL(admac_ch); return 0;
    case AA_SNR_R_AD_INTMASK: *offset = AA_ADMAC_REG_CHAN_INTMASK(admac_ch, irq_index); return 0;
    case AA_SNR_R_AD_RX_SRAM: *offset = AA_ADMAC_REG_RX_SRAM_SIZE; return 0;
    default: return -1;
    }
}
