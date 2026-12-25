/* SpkLinkRcpt / SpkPcmRcpt (see apple_audio_spk_rcpt.h).  Diagnostic only; nothing here touches hardware. */
#include "apple_audio_spk_rcpt.h"
#include "apple_dart.h"

static void Set(struct aa_slr_src *src, struct aa_spk_link_rcpt *r, const struct aa_machine *m, uint32_t id,
                uint8_t kind, uint8_t role, uint32_t offset, uint8_t index)
{
    src[id].kind = kind;
    src[id].role = role;
    src[id].index = index;
    src[id].reserved = 0;
    src[id].offset = offset;
    if (kind == AA_SLR_K_MMIO)
        r->e[id].addr = (uint32_t)(m->mmio[role].base + offset);
    else if (kind == AA_SLR_K_PTE_LO || kind == AA_SLR_K_PTE_HI)
        r->e[id].addr = offset; /* the IOVA */
    else
        r->e[id].addr = 0;
}

static uint32_t LowPort(uint32_t mask, uint32_t skip)
{
    uint32_t p;

    for (p = 0; p < 8u; p++)
        if ((mask & (1u << p)) && !skip--)
            return p;
    return 0xffu;
}

int AaSlrLayout(const struct aa_machine *m, uint32_t admac_ch, struct aa_spk_link_rcpt *r,
                struct aa_slr_src src[AA_SLR_N])
{
    const uint8_t CL = AA_MMIO_MCA_CLUSTER, SW = AA_MMIO_MCA_SWITCH, NC = AA_MMIO_NCO, AD = AA_MMIO_ADMAC,
                  DA = AA_MMIO_DART;
    uint32_t fe, p0, p1, hp, hfe, nco, sid, slot, i;
    uint64_t iova;

    if (!m || !r || !src || !m->soc || !m->speakers.present || !m->headphone.present || admac_ch >= 64u)
        return -1;
    fe = m->speakers.fe_cluster;
    p0 = LowPort(m->speakers.be_port_mask, 0);
    p1 = LowPort(m->speakers.be_port_mask, 1);
    hp = LowPort(m->headphone.be_port_mask, 0);
    hfe = m->headphone.fe_cluster;
    nco = m->soc->nco_for_cluster[fe & 7u];
    sid = m->dma.dart_stream;
    slot = AaRtSlotBytes(m->dma_window_bytes);
    if (p0 > 7u || hp > 7u || !slot || sid >= AA_DART_MAX_STREAMS)
        return -1;
    if (p1 > 7u)
        p1 = p0; /* a one-port speaker link: the second port entry repeats the first */
    for (i = 0; i < sizeof(*r); i++)
        ((uint8_t *)r)[i] = 0;
    r->version = AA_SLR_VERSION;
    r->count = AA_SLR_N;
    for (i = 0; i < AA_SLR_N; i++) {
        r->e[i].read = AA_SLR_NOT_READ;
        src[i].kind = AA_SLR_K_NONE;
    }
#define FE(id, off) Set(src, r, m, (id), AA_SLR_K_MMIO, CL, fe * AA_MCA_CLUSTER_STRIDE + (off), 0)
    FE(AA_SLR_FE_STATUS, AA_MCA_REG_STATUS);
    FE(AA_SLR_FE_MCLK_CONF, AA_MCA_REG_MCLK_CONF);
    FE(AA_SLR_FE_SYNCGEN_STATUS, AA_MCA_REG_SYNCGEN_STATUS);
    FE(AA_SLR_FE_SYNCGEN_MCLK_SEL, AA_MCA_REG_SYNCGEN_MCLK_SEL);
    FE(AA_SLR_FE_SYNCGEN_HI, AA_MCA_REG_SYNCGEN_HI_PERIOD);
    FE(AA_SLR_FE_SYNCGEN_LO, AA_MCA_REG_SYNCGEN_LO_PERIOD);
    FE(AA_SLR_FE_TX_STATUS, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS);
    FE(AA_SLR_FE_TX_CONF, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF);
    FE(AA_SLR_FE_TX_BITSTART, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART);
    FE(AA_SLR_FE_TX_MASK0, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x0u);
    FE(AA_SLR_FE_TX_MASK1, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x4u);
    FE(AA_SLR_FE_TX_MASK2, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x8u);
    FE(AA_SLR_FE_TX_MASK3, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0xcu);
    FE(AA_SLR_FE_RX_CONF, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF);
    FE(AA_SLR_FE_RX_BITSTART, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_BITSTART);
    FE(AA_SLR_FE_INTSTATE, AA_MCA_REG_INTSTATE);
    FE(AA_SLR_FE_INTMASK, AA_MCA_REG_INTMASK);
#undef FE
#define PORT(id, p)                                                                                         \
    do {                                                                                                    \
        Set(src, r, m, (id), AA_SLR_K_MMIO, CL, (p) * AA_MCA_CLUSTER_STRIDE + AA_MCA_REG_PORT_ENABLES, 0);   \
        Set(src, r, m, (id) + 1u, AA_SLR_K_MMIO, CL, (p) * AA_MCA_CLUSTER_STRIDE + AA_MCA_REG_PORT_CLOCK_SEL, 0); \
        Set(src, r, m, (id) + 2u, AA_SLR_K_MMIO, CL, (p) * AA_MCA_CLUSTER_STRIDE + AA_MCA_REG_PORT_DATA_SEL, 0); \
    } while (0)
    PORT(AA_SLR_P0_ENABLES, p0);
    PORT(AA_SLR_P1_ENABLES, p1);
    PORT(AA_SLR_HP_ENABLES, hp);
#undef PORT
    Set(src, r, m, AA_SLR_SW_FE_A, AA_SLR_K_MMIO, SW, fe * AA_MCA_SWITCH_STRIDE, 0);
    Set(src, r, m, AA_SLR_SW_FE_B, AA_SLR_K_MMIO, SW, fe * AA_MCA_SWITCH_STRIDE + 0x4000u, 0);
    Set(src, r, m, AA_SLR_SW_HP_A, AA_SLR_K_MMIO, SW, hfe * AA_MCA_SWITCH_STRIDE, 0);
    for (i = 0; i < 5u; i++)
        Set(src, r, m, AA_SLR_NCO_CTRL + i, AA_SLR_K_MMIO, NC, nco * AA_NCO_CHANNEL_STRIDE + 4u * i, 0);
    Set(src, r, m, AA_SLR_AD_TX_SRAM, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_TX_SRAM_SIZE, 0);
    Set(src, r, m, AA_SLR_AD_RX_SRAM, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_RX_SRAM_SIZE, 0);
    Set(src, r, m, AA_SLR_AD_CHAN_CTL, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_CHAN_CTL(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_INTSTATUS, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_CHAN_INTSTATUS(admac_ch, m->soc->admac_irq_index), 0);
    Set(src, r, m, AA_SLR_AD_INTMASK, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_CHAN_INTMASK(admac_ch, m->soc->admac_irq_index), 0);
    Set(src, r, m, AA_SLR_AD_BUS_WIDTH, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_BUS_WIDTH(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_CARVEOUT, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_CARVEOUT(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_FIFOCTL, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_FIFOCTL(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_RESIDUE, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_RESIDUE(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_DESC_RING, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_DESC_RING(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_REPORT_RING, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_REPORT_RING(admac_ch), 0);
    Set(src, r, m, AA_SLR_AD_GLOBAL_INTSTATE, AA_SLR_K_MMIO, AD, AA_ADMAC_REG_GLOBAL_INTSTATE(m->soc->admac_irq_index), 0);
    Set(src, r, m, AA_SLR_DART_ENABLED, AA_SLR_K_MMIO, DA, AA_DART_REG_ENABLED_STREAMS, 0);
    Set(src, r, m, AA_SLR_DART_TCR, AA_SLR_K_MMIO, DA, AA_DART_REG_TCR(sid), 0);
    Set(src, r, m, AA_SLR_DART_TTBR0, AA_SLR_K_MMIO, DA, AA_DART_REG_TTBR(sid, 0), 0);
    Set(src, r, m, AA_SLR_DART_CONFIG, AA_SLR_K_MMIO, DA, AA_DART_REG_CONFIG, 0);
    for (i = 0; i < AA_RT_RING_PACKETS && i < 2u; i++) {
        uint64_t off = 0;
        if (AaRtIovaOffset(AA_RT_SPEAKER, i, m->dma_window_bytes, &off))
            return -1;
        iova = m->dma.iova_base + off;
        Set(src, r, m, AA_SLR_PTE0_LO + 2u * i, AA_SLR_K_PTE_LO, 0, (uint32_t)iova, (uint8_t)i);
        Set(src, r, m, AA_SLR_PTE0_HI + 2u * i, AA_SLR_K_PTE_HI, 0, (uint32_t)iova, (uint8_t)i);
    }
    for (i = 0; i < 4u; i++)
        Set(src, r, m, AA_SLR_DESC0_IOVA + i, AA_SLR_K_DESC, 0, 0, (uint8_t)i);
    {
        uint64_t off = 0;
        if (AaRtIovaOffset(AA_RT_SPEAKER, 0, m->dma_window_bytes, &off))
            return -1;
        iova = m->dma.iova_base + off + AA_DART_PAGE;
        Set(src, r, m, AA_SLR_PTE0B_LO, AA_SLR_K_PTE_LO, 0, (uint32_t)iova, 0);
        Set(src, r, m, AA_SLR_PTE0B_HI, AA_SLR_K_PTE_HI, 0, (uint32_t)iova, 0);
    }
    Set(src, r, m, AA_SLR_NCO0_CTRL, AA_SLR_K_MMIO, NC, m->soc->nco_for_cluster[hfe & 7u] * AA_NCO_CHANNEL_STRIDE, 0);
    for (i = 0; i < AA_SLR_N; i++)
        if (src[i].kind == AA_SLR_K_MMIO && ((uint64_t)src[i].offset + 4u > m->mmio[src[i].role].size))
            return -1; /* never outside the mapped range */
    return 0;
}

static int RoleOf(const struct aa_op *op, uint8_t *role, uint32_t *off)
{
    switch (op->block) {
    case AA_BLOCK_MCA_CLUSTER:
        *role = AA_MMIO_MCA_CLUSTER;
        *off = (uint32_t)op->unit * AA_MCA_CLUSTER_STRIDE + op->offset;
        return 0;
    case AA_BLOCK_MCA_SWITCH:
        *role = AA_MMIO_MCA_SWITCH;
        *off = op->offset; /* absolute switch offsets (hw_exec.c) */
        return 0;
    case AA_BLOCK_NCO:
        *role = AA_MMIO_NCO;
        *off = (uint32_t)op->unit * AA_NCO_CHANNEL_STRIDE + op->offset;
        return 0;
    case AA_BLOCK_ADMAC:
        *role = AA_MMIO_ADMAC;
        *off = op->offset;
        return 0;
    case AA_BLOCK_DART:
        *role = AA_MMIO_DART;
        *off = op->offset;
        return 0;
    default:
        return -1;
    }
}

void AaSlrEcho(struct aa_spk_link_rcpt *r, const struct aa_slr_src src[AA_SLR_N], const struct aa_plan *plan)
{
    uint32_t i, k, off;
    uint8_t role;

    if (!r || !src || !plan || plan->count > AA_PLAN_MAX_OPS)
        return;
    r->echoes++;
    for (i = 0; i < plan->count; i++) {
        const struct aa_op *op = &plan->ops[i];
        if ((op->kind != AA_OP_WRITE && op->kind != AA_OP_MODIFY) || RoleOf(op, &role, &off))
            continue;
        for (k = 0; k < AA_SLR_N; k++) {
            struct aa_slr_entry *e = &r->e[k];
            if (src[k].kind != AA_SLR_K_MMIO || src[k].role != role || src[k].offset != off)
                continue;
            if (op->kind == AA_OP_WRITE) {
                e->written = op->value;
                e->mask = 0xffffffffu;
            } else {
                e->written = (e->written & ~op->mask) | (op->value & op->mask);
                e->mask |= op->mask;
            }
        }
    }
}

void AaSlrEchoWord(struct aa_spk_link_rcpt *r, uint32_t id, uint32_t value)
{
    if (!r || id >= AA_SLR_N)
        return;
    r->e[id].written = value;
    r->e[id].mask = 0xffffffffu;
}

void AaSlrEchoPte(struct aa_spk_link_rcpt *r, const struct aa_slr_src src[AA_SLR_N], uint32_t iova, uint64_t pte)
{
    uint32_t k;

    if (!r || !src)
        return;
    for (k = 0; k < AA_SLR_N; k++) {
        if (src[k].offset != iova || (src[k].kind != AA_SLR_K_PTE_LO && src[k].kind != AA_SLR_K_PTE_HI))
            continue;
        r->e[k].written = src[k].kind == AA_SLR_K_PTE_LO ? (uint32_t)pte : (uint32_t)(pte >> 32);
        r->e[k].mask = 0xffffffffu;
    }
}

void AaSprReset(struct aa_spk_pcm_rcpt *r, struct aa_spr_state *s)
{
    uint32_t i;

    if (r) {
        for (i = 0; i < sizeof(*r); i++)
            ((uint8_t *)r)[i] = 0;
        r->version = AA_SPR_VERSION;
        r->window = AA_SPR_WINDOW;
        for (i = 0; i < 2u; i++) {
            r->max[i] = -2147483647 - 1;
            r->min[i] = 2147483647;
            r->and_words[i] = 0xffffffffu;
        }
    }
    if (s) {
        s->prev[0] = s->prev[1] = 0;
        s->prev_valid = 0;
    }
}

static uint32_t SprStep(int32_t a, int32_t b)
{
    int64_t d = (int64_t)b - (int64_t)a;
    return (uint32_t)(d < 0 ? -d : d);
}

static void SprSample(struct aa_spk_pcm_rcpt *r, uint32_t c, uint32_t w)
{
    int32_t v = (int32_t)w;

    if (v > r->max[c])
        r->max[c] = v;
    if (v < r->min[c])
        r->min[c] = v;
    r->or_words[c] |= w;
    r->and_words[c] &= w;
}

void AaSprBoundary(struct aa_spk_pcm_rcpt *r, struct aa_spr_state *s, const volatile uint32_t *done,
                   const volatile uint32_t *next, uint32_t frames, uint32_t completion)
{
    uint32_t win, n, c, start, total, k;
    int32_t prev[2] = {0, 0};

    (void)s;
    if (!r || !done || !frames)
        return;
    r->chunks++;
    r->last_completion = completion;
    win = frames > 2u * AA_SPR_WINDOW ? AA_SPR_WINDOW : frames / 2u;
    start = frames - win;
    /* Lead: the first jump in the completed chunk before the window is the next lap's rewrite boundary. */
    for (n = 1; n < start; n++) {
        uint32_t found = 0;
        for (c = 0; c < 2u; c++)
            if (SprStep((int32_t)done[2u * (n - 1u) + c], (int32_t)done[2u * n + c]) > AA_SPR_JUMP)
                found = 1;
        if (found)
            break;
    }
    if (n < start) {
        uint32_t lead = frames + n;
        r->lead_seen++;
        r->lead_last = lead;
        if (!r->lead_min || lead < r->lead_min)
            r->lead_min = lead;
        if (lead > r->lead_max)
            r->lead_max = lead;
    } else {
        r->lead_none++;
    }
    /* The window: the completed chunk's tail, then (when given) the next chunk's head, as one sequence. */
    total = next ? 2u * win : win;
    if (next)
        r->windows++;
    if (r->windows == AA_SPR_FIRST_CHUNK && next) {
        r->first_at = completion;
        for (n = 0; n < 16u && n < 2u * win; n++)
            r->first[n] = done[2u * start + n];
    }
    for (k = 0; k < total; k++) {
        const volatile uint32_t *f = k < win ? &done[2u * (start + k)] : &next[2u * (k - win)];
        for (c = 0; c < 2u; c++) {
            uint32_t w = f[c];
            SprSample(r, c, w);
            if (k) {
                uint32_t step = SprStep(prev[c], (int32_t)w);
                if (step > r->max_step[c])
                    r->max_step[c] = step;
                if (step > AA_SPR_JUMP) {
                    r->jumps[c]++;
                    if (r->events < AA_SPR_EVENTS) {
                        struct aa_spr_event *e = &r->ev[r->events];
                        e->completion = completion;
                        e->offset = (int32_t)k - (int32_t)win;
                        e->step = step;
                        e->channel = c;
                    }
                    r->events++;
                }
            }
            prev[c] = (int32_t)w;
        }
    }
}

typedef char aa_sdr_size_check[(sizeof(struct aa_spk_dma_rcpt) == AA_SDR_BYTES) ? 1 : -1];
typedef char aa_sde_size_check[(sizeof(struct aa_spk_dart_rcpt) == AA_SDE_BYTES) ? 1 : -1];

uint32_t AaSdrPageCount(uint32_t ring_bytes)
{
    uint32_t n = ring_bytes / AA_SDR_CPU_PAGE + (ring_bytes % AA_SDR_CPU_PAGE ? 1u : 0u);

    return n > AA_SDR_PAGES ? AA_SDR_PAGES : n;
}

uint32_t AaSdrPageOffset(uint32_t ring_bytes, uint32_t i)
{
    if (i == AA_SDR_PAGES - 1u && ring_bytes)
        return (ring_bytes - 1u) / AA_SDR_CPU_PAGE * AA_SDR_CPU_PAGE; /* the last page, however many there are */
    return i * AA_SDR_CPU_PAGE;
}

int AaDartWalk(uint32_t ttbr, const volatile uint64_t *l1, uint64_t l1_pa, const volatile uint64_t *l2, uint64_t l2_pa,
               uint32_t iova, struct aa_sdr_page *p)
{
    uint64_t pa;

    if (!p)
        return -1;
    p->iova = iova;
    p->l1e = p->l2e = p->dma_pa = 0;
    if (!l1 || !l2 || !l1_pa || AaDartTtbrPa(ttbr) != l1_pa)
        return -1;
    p->l1e = l1[AaDartL1Index(iova)];
    if (!l2_pa || AaDartEntryPa(p->l1e) != l2_pa)
        return -1;
    p->l2e = l2[AaDartL2Index(iova)];
    pa = AaDartEntryPa(p->l2e);
    if (!pa)
        return -1;
    p->dma_pa = pa + (iova & (AA_DART_PAGE - 1u));
    return 0;
}
