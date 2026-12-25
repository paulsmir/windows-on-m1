/*
 * Apple-silicon audio deterministic planning helpers.  See apple_audio_hw.h and
 * docs/drivers/audio/DESIGN.md for the sources of every register fact.
 */
#include "apple_audio_hw.h"

/* ---------------------------------------------------------------- NCO -- */

#define AA_LFSR_POLY 0xa01u
#define AA_LFSR_INIT 0x7ffu
#define AA_LFSR_PERIOD 2047u
#define AA_NCO_COARSE_OFFSET 2u
#define AA_NCO_TABLE_SIZE 2048u

static uint32_t AaLfsrStep(uint32_t state)
{
    return (state & 1u) ? ((state >> 1) ^ (AA_LFSR_POLY >> 1)) : (state >> 1);
}

/*
 * Coarse-divider encoding.  The hardware counts coarse divider k with the
 * Galois LFSR state reached after (AA_LFSR_PERIOD - k + 1) steps from the
 * initial state; k = 0 is the special value 0.
 */
static uint32_t AaNcoCoarseEncode(uint32_t k)
{
    uint32_t state = AA_LFSR_INIT;
    uint32_t i;

    if (k == 0 || k >= AA_NCO_TABLE_SIZE)
        return 0;
    for (i = AA_LFSR_PERIOD; i >= k; i--)
        state = AaLfsrStep(state);
    return state;
}

static int AaNcoCoarseDecode(uint32_t state, uint32_t *k)
{
    uint32_t s = AA_LFSR_INIT;
    uint32_t i;

    if (state == 0) {
        *k = 0;
        return 0;
    }
    for (i = AA_LFSR_PERIOD; i > 0; i--) {
        s = AaLfsrStep(s);
        if (s == state) {
            *k = i;
            return 0;
        }
    }
    return -1;
}

int AaNcoCompute(uint64_t fin_hz, uint32_t fout_hz, struct aa_nco_regs *out)
{
    uint64_t div64;
    uint32_t div, coarse, inc1;

    if (!out || fout_hz == 0 || fin_hz == 0 || fin_hz > 0x7fffffffull)
        return -1;
    div64 = (2ull * fin_hz) / fout_hz;
    if (div64 > 0xffffffffull)
        return -1;
    div = (uint32_t)div64;
    coarse = div / 4u;
    if (coarse < AA_NCO_COARSE_OFFSET || coarse >= AA_NCO_COARSE_OFFSET + AA_NCO_TABLE_SIZE)
        return -1;
    inc1 = (uint32_t)(2ull * fin_hz - (uint64_t)div * fout_hz);
    out->div = (AaNcoCoarseEncode(coarse - AA_NCO_COARSE_OFFSET) << 2) | (div & 3u);
    out->inc1 = inc1;
    out->inc2 = inc1 - fout_hz; /* two's complement, as the hardware expects */
    return 0;
}

uint32_t AaNcoRate(uint64_t fin_hz, const struct aa_nco_regs *regs)
{
    uint32_t k, div, incbase;
    uint64_t denom;

    if (!regs || AaNcoCoarseDecode((regs->div >> 2) & 0x7ffu, &k))
        return 0;
    if (regs->inc1 >= 0x80000000u || regs->inc2 < 0x80000000u ||
        (regs->inc1 == 0 && regs->inc2 == 0))
        return 0;
    div = (k + AA_NCO_COARSE_OFFSET) * 4u + (regs->div & 3u);
    incbase = regs->inc1 - regs->inc2;
    denom = (uint64_t)div * incbase + regs->inc1;
    if (denom == 0)
        return 0;
    return (uint32_t)((2ull * fin_hz * incbase) / denom);
}

/* ---------------------------------------------------------------- plans -- */

static int AaPush(struct aa_plan *plan, uint8_t kind, uint8_t block, uint8_t unit,
                  uint32_t offset, uint32_t mask, uint32_t value)
{
    struct aa_op *op;

    if (plan->count >= AA_PLAN_MAX_OPS)
        return -1;
    op = &plan->ops[plan->count++];
    op->kind = kind;
    op->block = block;
    op->unit = unit;
    op->reserved = 0;
    op->offset = offset;
    op->mask = mask;
    op->value = value;
    return 0;
}

#define CL_W(u, off, val) AaPush(plan, AA_OP_WRITE, AA_BLOCK_MCA_CLUSTER, (uint8_t)(u), (off), 0xffffffffu, (val))
#define CL_M(u, off, msk, val) AaPush(plan, AA_OP_MODIFY, AA_BLOCK_MCA_CLUSTER, (uint8_t)(u), (off), (msk), (val))
#define CL_X(u, off, msk) AaPush(plan, AA_OP_EXPECT_CLEAR, AA_BLOCK_MCA_CLUSTER, (uint8_t)(u), (off), (msk), 0)
#define SW_W(u, off, val) AaPush(plan, AA_OP_WRITE, AA_BLOCK_MCA_SWITCH, (uint8_t)(u), (off), 0xffffffffu, (val))
#define NCO_W(u, off, val) AaPush(plan, AA_OP_WRITE, AA_BLOCK_NCO, (uint8_t)(u), (off), 0xffffffffu, (val))
#define NCO_M(u, off, msk, val) AaPush(plan, AA_OP_MODIFY, AA_BLOCK_NCO, (uint8_t)(u), (off), (msk), (val))
#define DELAY(us) AaPush(plan, AA_OP_DELAY_US, 0, 0, 0, 0, (us))

static uint32_t AaPopcount(uint32_t v)
{
    uint32_t n = 0;
    while (v) {
        v &= v - 1u;
        n++;
    }
    return n;
}

/* Keep the lowest nchans set bits (Asahi mca_crop_mask semantics). */
static uint32_t AaCropMask(uint32_t mask, uint32_t nchans)
{
    while (AaPopcount(mask) > nchans) {
        uint32_t top = 31u;
        while (!(mask & (1u << top)))
            top--;
        mask &= ~(1u << top);
    }
    return mask;
}

int AaMcaLinkValid(const struct aa_link_config *link)
{
    if (!link)
        return 0;
    if (link->nclusters == 0 || link->nclusters > 8 || link->fe_cluster >= link->nclusters ||
        link->be_port >= link->nclusters || (link->be_port_mask >> link->nclusters) != 0)
        return 0;
    if (link->channels < 1 || link->channels > 4 || link->slots < 1 || link->slots > 16)
        return 0;
    if (link->slot_width != 16 && link->slot_width != 20 && link->slot_width != 24 &&
        link->slot_width != 32)
        return 0;
    if (link->sample_width < 16 || link->sample_width > 32)
        return 0;
    if (link->bclk_ratio != (uint32_t)link->slots * link->slot_width)
        return 0;
    if (link->slot_mask == 0 || (link->slot_mask >> link->slots) != 0 ||
        AaPopcount(link->slot_mask) < link->channels)
        return 0;
    if (link->sample_rate < 8000 || link->sample_rate > 192000)
        return 0;
    if (link->max_bclk_hz == 0 || (uint64_t)link->bclk_ratio * link->sample_rate > link->max_bclk_hz)
        return 0;
    return 1;
}

uint32_t AaMcaNcoRate(const struct aa_link_config *link)
{
    return AaMcaLinkValid(link) ? (uint32_t)link->bclk_ratio * link->sample_rate : 0;
}

uint32_t AaMcaLinkPorts(const struct aa_link_config *link)
{
    return AaMcaLinkValid(link) ? ((uint32_t)link->be_port_mask | (1u << link->be_port)) : 0u;
}

/* The forbidden-port guard: a plan never addresses a port of the machine's other link (the headphone
 * link carries the speaker ports as forbidden, the speaker link the headphone port). */
static int AaTxAllowed(const struct aa_link_config *link)
{
    return AaMcaLinkValid(link) && !(AaMcaLinkPorts(link) & link->forbidden_port_mask);
}

/* Provider plans (the FE drives the port clocks: headphones, speakers) refuse a consumer link, and the
 * consumer (sense) plans refuse a provider link: no port, NCO or FE clock write can come from a sense link. */
static int AaProviderAllowed(const struct aa_link_config *link)
{
    return AaTxAllowed(link) && !link->consumer;
}

static int AaConsumerAllowed(const struct aa_link_config *link)
{
    return AaTxAllowed(link) && link->consumer == 1u;
}

static uint32_t AaWidthBits(uint32_t slot_width)
{
    switch (slot_width) {
    case 16: return AA_MCA_CONF_WIDTH_16;
    case 20: return AA_MCA_CONF_WIDTH_20;
    case 24: return AA_MCA_CONF_WIDTH_24;
    default: return AA_MCA_CONF_WIDTH_32;
    }
}

int AaMcaPlanTxConfigure(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, p, ports, conf, conf_mask, adapter, pad, nch;
    struct aa_nco_regs nco;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link) || AaNcoCompute(link->nco_fin_hz, AaMcaNcoRate(link), &nco))
        return -1;
    c = link->fe_cluster;
    ports = AaMcaLinkPorts(link);

    /* FE set_fmt: I2S + IB_IF -> no BCLK_POL, bit start 1 (TX and RX). */
    r |= CL_M(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, AA_MCA_CONF_BCLK_POL, 0);
    r |= CL_M(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF, AA_MCA_CONF_BCLK_POL, 0);
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART, 1);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_BITSTART, 1);

    /* BE startup of every port of the link (one BE per port, mca_be_startup): route FE TXA data and FE
     * clocks onto the port pins. */
    for (p = 0; p < link->nclusters; p++) {
        if (!(ports & (1u << p)))
            continue;
        r |= CL_W(p, AA_MCA_REG_PORT_DATA_SEL, 1u << (c * 2u));
        r |= CL_M(p, AA_MCA_REG_PORT_ENABLES, AA_MCA_PORT_ENABLES_TX_DATA, AA_MCA_PORT_ENABLES_TX_DATA);
        r |= CL_W(p, AA_MCA_REG_PORT_CLOCK_SEL, (c + 1u) << 8);
        r |= CL_M(p, AA_MCA_REG_PORT_ENABLES, AA_MCA_PORT_ENABLES_CLOCKS, AA_MCA_PORT_ENABLES_CLOCKS);
    }

    /* FE hw_params: SERDES format, slot masks, DMA adapter, frame sync, NCO rate. */
    conf_mask = AA_MCA_CONF_WIDTH_MASK | AA_MCA_CONF_NCHANS_MASK | AA_MCA_CONF_SYNC_SEL_MASK |
                AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 | AA_MCA_CONF_UNK3;
    conf = (uint32_t)(link->slots - 1u) | AaWidthBits(link->slot_width) |
           ((c + 1u) << AA_MCA_CONF_SYNC_SEL_SHIFT) | AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 |
           AA_MCA_CONF_UNK3;
    r |= CL_M(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, conf_mask, conf);
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x0u, 0xffffffffu);
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x4u,
              ~AaCropMask(link->slot_mask, link->channels));
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0x8u, 0xffffffffu);
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_SLOTMASK + 0xcu, ~link->slot_mask);

    pad = 32u - link->sample_width;
    nch = link->channels;
    adapter = (nch << AA_MCA_DMA_ADAPTER_NCHANS_SHIFT) |
              (2u << AA_MCA_DMA_ADAPTER_TX_NCHANS_SHIFT) |
              (2u << AA_MCA_DMA_ADAPTER_RX_NCHANS_SHIFT) |
              (pad << AA_MCA_DMA_ADAPTER_TX_LSB_PAD_SHIFT) |
              (pad << AA_MCA_DMA_ADAPTER_RX_MSB_PAD_SHIFT);
    r |= SW_W(c, c * AA_MCA_SWITCH_STRIDE, adapter);

    r |= CL_W(c, AA_MCA_REG_SYNCGEN_HI_PERIOD, (link->bclk_ratio / 2u) - 1u);
    r |= CL_W(c, AA_MCA_REG_SYNCGEN_LO_PERIOD, ((link->bclk_ratio + 1u) / 2u) - 1u);
    r |= CL_W(c, AA_MCA_REG_MCLK_CONF, AA_MCA_MCLK_CONF_DIV1);

    {
        uint32_t n = link->nco_channel;
        r |= NCO_M(n, AA_NCO_REG_CTRL, AA_NCO_CTRL_ENABLE, 0);
        r |= NCO_W(n, AA_NCO_REG_DIV, nco.div);
        r |= NCO_W(n, AA_NCO_REG_INC1, nco.inc1);
        r |= NCO_W(n, AA_NCO_REG_INC2, nco.inc2);
        r |= NCO_W(n, AA_NCO_REG_ACCINIT, AA_NCO_ACCINIT_NEUTRAL);
    }
    return r ? -1 : 0;
}

int AaMcaPlanClocksOn(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    c = link->fe_cluster;
    r |= NCO_M(link->nco_channel, AA_NCO_REG_CTRL, AA_NCO_CTRL_ENABLE, AA_NCO_CTRL_ENABLE);
    r |= CL_W(c, AA_MCA_REG_SYNCGEN_MCLK_SEL, c + 1u);
    r |= CL_M(c, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_SYNCGEN_EN, AA_MCA_SYNCGEN_EN);
    r |= CL_M(c, AA_MCA_REG_STATUS, AA_MCA_STATUS_MCLK_EN, AA_MCA_STATUS_MCLK_EN);
    return r ? -1 : 0;
}

int AaMcaPlanTxArm(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, conf, st;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    c = link->fe_cluster;
    conf = AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF;
    st = AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS;
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 0);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 7u << AA_MCA_CONF_SYNC_SEL_SHIFT);
    r |= CL_M(c, st, AA_MCA_SERDES_EN | AA_MCA_SERDES_RST, AA_MCA_SERDES_RST);
    r |= DELAY(50);
    r |= CL_X(c, st, AA_MCA_SERDES_RST);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 0);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, (c + 1u) << AA_MCA_CONF_SYNC_SEL_SHIFT);
    r |= DELAY(100);
    return r ? -1 : 0;
}

int AaMcaPlanTxRun(const struct aa_link_config *link, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS,
                AA_MCA_SERDES_EN | AA_MCA_SERDES_RST, AA_MCA_SERDES_EN);
}

int AaMcaPlanTxStop(const struct aa_link_config *link, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_TX_OFF + AA_MCA_SERDES_STATUS, AA_MCA_SERDES_EN, 0);
}

int AaMcaPlanTxShutdown(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, p, ports;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    c = link->fe_cluster;
    ports = AaMcaLinkPorts(link);
    /* FE clocks off first (codec has been muted before this plan runs). */
    r |= CL_M(c, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_SYNCGEN_EN, 0);
    r |= CL_M(c, AA_MCA_REG_STATUS, AA_MCA_STATUS_MCLK_EN, 0);
    r |= NCO_M(link->nco_channel, AA_NCO_REG_CTRL, AA_NCO_CTRL_ENABLE, 0);
    /* BE shutdown of every port: data, then port clocks. */
    for (p = 0; p < link->nclusters; p++) {
        if (!(ports & (1u << p)))
            continue;
        r |= CL_M(p, AA_MCA_REG_PORT_ENABLES, AA_MCA_PORT_ENABLES_TX_DATA, 0);
        r |= CL_W(p, AA_MCA_REG_PORT_DATA_SEL, 0);
        r |= CL_M(p, AA_MCA_REG_PORT_ENABLES, AA_MCA_PORT_ENABLES_CLOCKS, 0);
        r |= CL_W(p, AA_MCA_REG_PORT_CLOCK_SEL, 0);
    }
    return r ? -1 : 0;
}

/* ---------------------------------------------------------------- misc -- */

uint32_t AaGpioPinOffset(uint32_t pin)
{
    return pin * 4u;
}

uint32_t AaGpioOutputValue(uint32_t current, int high)
{
    /* Keep pull/drive/group bits; force output mode and data. */
    uint32_t value = (current & ~0xfu) | (1u << 1);
    return high ? (value | 1u) : value;
}

/* ---------------------------------------------------------------- I2C -- */

uint32_t AaI2cCtlValue(uint32_t ref_hz, uint32_t bus_hz, uint32_t rev)
{
    uint32_t div, ctl;

    if (bus_hz == 0 || ref_hz == 0)
        return 0;
    div = (ref_hz + 16u * bus_hz - 1u) / (16u * bus_hz);
    if (div < 4u || div > 0xffu)
        return 0;
    ctl = AA_I2C_CTL_MTR | AA_I2C_CTL_MRR | AA_I2C_CTL_UJM | div;
    if (rev >= AA_I2C_REV_NEEDS_EN)
        ctl |= AA_I2C_CTL_EN; /* EXP2691: REV 6 without EN never starts a transfer */
    return ctl;
}

uint32_t AaI2cEncodeWrite(uint8_t addr7, const uint8_t *data, uint32_t len, uint32_t *words,
                          uint32_t max_words)
{
    uint32_t i;

    if (addr7 > 0x7fu || !data || !words || len == 0 || len > AA_I2C_MAX_WRITE ||
        max_words < len + 1u)
        return 0;
    words[0] = AA_I2C_TX_START | ((uint32_t)addr7 << 1);
    for (i = 0; i < len; i++)
        words[1u + i] = data[i];
    words[len] |= AA_I2C_TX_STOP;
    return len + 1u;
}

uint32_t AaI2cEncodeRegRead(uint8_t addr7, uint8_t reg, uint32_t len, uint32_t *words,
                            uint32_t max_words)
{
    if (addr7 > 0x7fu || !words || len == 0 || len > 0xffu || max_words < 4u)
        return 0;
    words[0] = AA_I2C_TX_START | ((uint32_t)addr7 << 1);
    words[1] = reg;
    words[2] = AA_I2C_TX_START | ((uint32_t)addr7 << 1) | 1u;
    words[3] = AA_I2C_TX_READ | AA_I2C_TX_STOP | len;
    return 4u;
}

/* -------------------------------------------------------------- ADMAC -- */

#define AD_W(off, val) AaPush(plan, AA_OP_WRITE, AA_BLOCK_ADMAC, 0, (off), 0xffffffffu, (val))

int AaAdmacPlanChannelSetup(uint32_t ch, uint32_t word_bytes, uint32_t frame_words,
                            uint32_t carveout_block, uint32_t sram_size, struct aa_plan *plan)
{
    uint32_t bw, frame;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (ch >= 64u || (carveout_block + 1u) * AA_ADMAC_SRAM_BLOCK > sram_size ||
        sram_size > 0x10000u)
        return -1;
    switch (word_bytes) {
    case 1: bw = 0x0u; break;
    case 2: bw = 0x1u; break;
    case 4: bw = 0x2u; break;
    default: return -1;
    }
    switch (frame_words) {
    case 1: frame = 0x00u; break;
    case 2: frame = 0x10u; break;
    case 4: frame = 0x20u; break;
    default: return -1;
    }
    r |= AD_W(AA_ADMAC_REG_CHAN_CTL(ch), AA_ADMAC_CHAN_CTL_RST_RINGS);
    r |= AD_W(AA_ADMAC_REG_CHAN_CTL(ch), 0);
    r |= AD_W(AA_ADMAC_REG_CARVEOUT(ch), (AA_ADMAC_SRAM_BLOCK << 16) | (carveout_block * AA_ADMAC_SRAM_BLOCK));
    r |= AaPush(plan, AA_OP_MODIFY, AA_BLOCK_ADMAC, 0, AA_ADMAC_REG_BUS_WIDTH(ch), 0xffu, bw | frame);
    r |= AD_W(AA_ADMAC_REG_FIFOCTL(ch), (AaAdmacFifoBytes(word_bytes) << 16) |
                                        (AA_ADMAC_FIFO_THRESHOLD_WORDS * word_bytes));
    return r ? -1 : 0;
}

uint32_t AaAdmacFifoBytes(uint32_t word_bytes)
{
    return AA_ADMAC_FIFO_LIMIT_WORDS * word_bytes;
}

int AaAdmacPlanStart(uint32_t ch, uint32_t irq_index, struct aa_plan *plan)
{
    int r = 0;
    uint32_t bit;

    if (!plan)
        return -1;
    plan->count = 0;
    if (ch >= 64u || irq_index > 3u)
        return -1;
    bit = 1u << (ch / 2u);
    r |= AD_W(AA_ADMAC_REG_CHAN_INTSTATUS(ch, irq_index), AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR);
    r |= AD_W(AA_ADMAC_REG_CHAN_INTMASK(ch, irq_index), AA_ADMAC_STATUS_DESC_DONE | AA_ADMAC_STATUS_ERR);
    r |= AD_W((ch & 1u) ? AA_ADMAC_REG_RX_START : AA_ADMAC_REG_TX_START, bit);
    return r ? -1 : 0;
}

int AaAdmacPlanStop(uint32_t ch, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (ch >= 64u)
        return -1;
    return AD_W((ch & 1u) ? AA_ADMAC_REG_RX_STOP : AA_ADMAC_REG_TX_STOP, 1u << (ch / 2u));
}

int AaAdmacDescriptor(uint64_t iova, uint32_t len, uint32_t words[4])
{
    if (!words || len == 0 || (len & 3u) || (iova & 3u))
        return -1;
    words[0] = (uint32_t)iova;
    words[1] = (uint32_t)(iova >> 32);
    words[2] = len;
    words[3] = AA_ADMAC_DESC_NOTIFY;
    return 0;
}

/* ------------------------------------------------------------ RT ring -- */

uint32_t AaRtSlotBytes(uint32_t window_bytes)
{
    uint32_t slot = window_bytes / (AA_RT_HP_DIRS * AA_RT_RING_PACKETS);
    return (slot & 0x3fffu) ? 0 : slot;
}

uint64_t AaRtIovaSpan(uint32_t window_bytes)
{
    return (uint64_t)AaRtSlotBytes(window_bytes) * (AA_RT_DIRS * AA_RT_RING_PACKETS);
}

uint32_t AaRtAdmacCarveoutBlock(enum aa_rt_dir dir)
{
    switch (dir) {
    case AA_RT_RENDER: return 0u;  /* TX SRAM block 0 */
    case AA_RT_CAPTURE: return 0u; /* RX SRAM block 0 */
    case AA_RT_SPEAKER: return 1u; /* TX SRAM block 1 */
    case AA_RT_SENSE: return 1u;   /* RX SRAM block 1 (sense stage 1) */
    default: return 0xffffffffu;
    }
}

int AaRtPacketValid(uint32_t packet_bytes, uint32_t frame_bytes, uint32_t window_bytes)
{
    uint32_t slot = AaRtSlotBytes(window_bytes);

    if (!packet_bytes || !frame_bytes || !slot || (packet_bytes & 3u) || packet_bytes % frame_bytes)
        return 0;
    return packet_bytes <= slot;
}

uint32_t AaRtChunkBytes(uint32_t count, uint32_t packet_bytes, uint32_t frame_bytes, uint32_t window_bytes,
                        uint32_t *buffers)
{
    uint32_t half;

    if (buffers)
        *buffers = 0;
    if ((count != 1u && count != AA_RT_RING_PACKETS) || !AaRtPacketValid(packet_bytes, frame_bytes, window_bytes))
        return 0;
    if (buffers)
        *buffers = count;
    if (count == AA_RT_RING_PACKETS)
        return packet_bytes;
    half = packet_bytes / 2u;
    if ((packet_bytes % (2u * frame_bytes)) == 0 && (half & 3u) == 0)
        return half;
    return packet_bytes;
}

void AaRtDescriptor(uint32_t count, uint32_t ring, uint32_t packet_bytes, uint32_t chunk_bytes, uint32_t *buffer,
                    uint32_t *offset)
{
    if (count == AA_RT_RING_PACKETS) {
        *buffer = ring;
        *offset = 0;
    } else {
        *buffer = 0;
        *offset = chunk_bytes < packet_bytes ? ring * chunk_bytes : 0; /* halves, or the whole buffer twice */
    }
}

int AaRtIovaOffset(enum aa_rt_dir dir, uint32_t packet, uint32_t window_bytes, uint64_t *offset)
{
    uint32_t slot = AaRtSlotBytes(window_bytes);

    /* AA_RT_SENSE (= AA_RT_DIRS): the two slots after the speaker's (sense stage 1). */
    if (!offset || !slot || (uint32_t)dir > AA_RT_SENSE || packet >= AA_RT_RING_PACKETS)
        return -1;
    *offset = (uint64_t)((uint32_t)dir * AA_RT_RING_PACKETS + packet) * slot;
    return 0;
}

int AaRtSpeakerTestOffset(uint32_t place, uint32_t packet, uint32_t window_bytes, uint64_t *offset)
{
    uint32_t slot = AaRtSlotBytes(window_bytes);

    switch (place) {
    case AA_SPK_PLACE_NORMAL: return AaRtIovaOffset(AA_RT_SPEAKER, packet, window_bytes, offset);
    case AA_SPK_PLACE_HEADPHONE: return AaRtIovaOffset(AA_RT_RENDER, packet, window_bytes, offset);
    case AA_SPK_PLACE_FREE: break;
    default: return -1;
    }
    if (!offset || !slot || packet >= AA_RT_RING_PACKETS)
        return -1;
    *offset = (uint64_t)(((uint32_t)AA_RT_SENSE + 1u) * AA_RT_RING_PACKETS + packet) * slot;
    return 0;
}

uint32_t AaRtPacketIndex(uint64_t completion)
{
    return (uint32_t)(completion % AA_RT_RING_PACKETS);
}

uint64_t AaRtPositionFrames(uint64_t completed, uint32_t packet_bytes, uint32_t frame_bytes)
{
    return frame_bytes ? completed * (packet_bytes / frame_bytes) : 0;
}

void AaRtPosReset(struct aa_rt_pos_state *s)
{
    if (s) {
        s->last_bytes = 0;
        s->rejects = 0;
        s->back = 0;
        s->disabled = 0;
        s->hold = 0;
    }
}

void AaRtPosRestart(struct aa_rt_pos_state *s)
{
    if (s)
        s->hold = 1;
}

int AaAdmacRingOccupied(uint32_t ring)
{
    uint32_t wr = ring & AA_ADMAC_RING_WRITE_SLOT;
    uint32_t rd = (ring & AA_ADMAC_RING_READ_SLOT) >> 4;

    if (wr != rd)
        return (int)((wr + 4u - rd) % 4u);
    if ((ring & (AA_ADMAC_RING_FULL | AA_ADMAC_RING_EMPTY)) == AA_ADMAC_RING_FULL)
        return 4;
    if ((ring & (AA_ADMAC_RING_FULL | AA_ADMAC_RING_EMPTY)) == AA_ADMAC_RING_EMPTY)
        return 0;
    return -1; /* equal slots with neither (or both) flags: not a ring state */
}

static uint64_t PosReject(struct aa_rt_pos_state *s, uint64_t fallback, uint32_t why, uint32_t *path)
{
    s->rejects++;
    if (why == AA_RT_POS_REJ_BACK)
        s->back++;
    if (s->rejects >= AA_RT_POS_REJECT_LIMIT)
        s->disabled = 1;
    if (fallback > s->last_bytes)
        s->last_bytes = fallback;
    *path = why;
    return s->last_bytes;
}

uint64_t AaRtPositionBytes(struct aa_rt_pos_state *s, uint64_t completed, uint32_t chunk_bytes, uint32_t in_flight,
                           const struct aa_rt_pos_regs *regs, uint32_t *path)
{
    uint64_t base = completed * chunk_bytes, pos;
    uint32_t dummy;
    int occ;

    if (!path)
        path = &dummy;
    if (!s) {
        *path = AA_RT_POS_CHUNK;
        return base;
    }
    if (!regs || s->disabled || !chunk_bytes) {
        if (base > s->last_bytes)
            s->last_bytes = base;
        *path = AA_RT_POS_CHUNK;
        return s->last_bytes;
    }
    occ = AaAdmacRingOccupied(regs->res2 > regs->res1 ? regs->ring1 : regs->ring2);
    if (occ < 0 || regs->res2 > chunk_bytes)
        return PosReject(s, base, AA_RT_POS_REJ_RANGE, path);
    if (regs->res2 > regs->res1)
        occ++;
    pos = (completed + (uint64_t)occ + 1u) * chunk_bytes - regs->res2;
    if (pos > (completed + in_flight) * chunk_bytes)
        return PosReject(s, base, AA_RT_POS_REJ_RANGE, path);
    if (pos < s->last_bytes) {
        if (s->hold) {
            *path = AA_RT_POS_HOLD;
            return s->last_bytes;
        }
        return PosReject(s, base, AA_RT_POS_REJ_BACK, path);
    }
    s->hold = 0;
    s->last_bytes = pos;
    *path = AA_RT_POS_RESIDUE;
    return pos;
}

int AaRtLastCapturePacket(uint64_t completed, uint32_t *last)
{
    if (!last || !completed)
        return -1;
    *last = (uint32_t)(completed - 1u);
    return 0;
}

uint64_t AaRtPacketStartQpc(uint64_t completion_qpc, uint32_t packet_bytes, uint32_t frame_bytes,
                            uint32_t sample_rate, uint64_t qpc_hz)
{
    uint64_t frames, ticks;

    if (!frame_bytes || !sample_rate)
        return completion_qpc;
    frames = packet_bytes / frame_bytes;
    ticks = (frames * qpc_hz + sample_rate / 2u) / sample_rate; /* rounded packet duration */
    return ticks > completion_qpc ? 0 : completion_qpc - ticks;
}

/* ------------------------------------------------------------- MCA RX -- */

int AaMcaPlanRxConfigure(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, p, ports, conf, conf_mask, adapter, pad;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    c = link->fe_cluster;
    ports = AaMcaLinkPorts(link);
    for (p = 0; p < link->nclusters; p++) {
        if (!(ports & (1u << p)))
            continue;
        r |= CL_W(p, AA_MCA_REG_PORT_CLOCK_SEL, (c + 1u) << 8);
        r |= CL_M(p, AA_MCA_REG_PORT_ENABLES, AA_MCA_PORT_ENABLES_CLOCKS, AA_MCA_PORT_ENABLES_CLOCKS);
    }
    conf_mask = AA_MCA_CONF_WIDTH_MASK | AA_MCA_CONF_NCHANS_MASK | AA_MCA_CONF_SYNC_SEL_MASK |
                AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 | AA_MCA_CONF_UNK3 | AA_MCA_CONF_NO_DATA_FEEDBACK;
    conf = (uint32_t)(link->slots - 1u) | AaWidthBits(link->slot_width) |
           ((c + 1u) << AA_MCA_CONF_SYNC_SEL_SHIFT) | AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 |
           AA_MCA_CONF_NO_DATA_FEEDBACK;
    r |= CL_M(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF, conf_mask, conf);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 0x0u, 0xffffffffu);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 0x4u, ~AaCropMask(link->slot_mask, link->channels));
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_PORT, ports);
    pad = 32u - link->sample_width;
    adapter = ((uint32_t)link->channels << AA_MCA_DMA_ADAPTER_NCHANS_SHIFT) |
              (2u << AA_MCA_DMA_ADAPTER_TX_NCHANS_SHIFT) | (2u << AA_MCA_DMA_ADAPTER_RX_NCHANS_SHIFT) |
              (pad << AA_MCA_DMA_ADAPTER_TX_LSB_PAD_SHIFT) | (pad << AA_MCA_DMA_ADAPTER_RX_MSB_PAD_SHIFT);
    r |= SW_W(c, c * AA_MCA_SWITCH_STRIDE + 0x4000u, adapter);
    return r ? -1 : 0;
}

/* ------------------------------------------------------- MCA sense (consumer) -- */

int AaMcaPlanSenseConfigure(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, conf, conf_mask, adapter, pad;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaConsumerAllowed(link))
        return -1;
    c = link->fe_cluster;
    /* mca_fe_set_fmt: I2S + IB_IF -> no BCLK_POL, bit start 1 (TXA and RX, as Linux writes both). */
    r |= CL_M(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_CONF, AA_MCA_CONF_BCLK_POL, 0);
    r |= CL_M(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF, AA_MCA_CONF_BCLK_POL, 0);
    r |= CL_W(c, AA_MCA_TX_OFF + AA_MCA_TX_SERDES_BITSTART, 1);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_BITSTART, 1);
    /* mca_fe_hw_params (capture): mca_configure_serdes on RXB, then DMA adapter B. */
    conf_mask = AA_MCA_CONF_WIDTH_MASK | AA_MCA_CONF_NCHANS_MASK | AA_MCA_CONF_SYNC_SEL_MASK |
                AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 | AA_MCA_CONF_UNK3 | AA_MCA_CONF_NO_DATA_FEEDBACK;
    conf = (uint32_t)(link->slots - 1u) | AaWidthBits(link->slot_width) |
           ((c + 1u) << AA_MCA_CONF_SYNC_SEL_SHIFT) | AA_MCA_CONF_UNK1 | AA_MCA_CONF_UNK2 |
           AA_MCA_CONF_NO_DATA_FEEDBACK;
    r |= CL_M(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF, conf_mask, conf);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 0x0u, 0xffffffffu);
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_SLOTMASK + 0x4u, ~AaCropMask(link->slot_mask, link->channels));
    r |= CL_W(c, AA_MCA_RX_OFF + AA_MCA_RX_SERDES_PORT, AaMcaLinkPorts(link));
    pad = 32u - link->sample_width;
    adapter = ((uint32_t)link->channels << AA_MCA_DMA_ADAPTER_NCHANS_SHIFT) |
              (2u << AA_MCA_DMA_ADAPTER_TX_NCHANS_SHIFT) | (2u << AA_MCA_DMA_ADAPTER_RX_NCHANS_SHIFT) |
              (pad << AA_MCA_DMA_ADAPTER_TX_LSB_PAD_SHIFT) | (pad << AA_MCA_DMA_ADAPTER_RX_MSB_PAD_SHIFT);
    r |= SW_W(c, c * AA_MCA_SWITCH_STRIDE + 0x4000u, adapter); /* REG_DMA_ADAPTER_B */
    /* !mca_fe_clocks_in_use (no port is driven by this FE): FSYNC periods and the MCLK divider.  Linux also
     * sets the cluster's NCO rate here; this plan does not - a consumer never enables its NCO channel. */
    r |= CL_W(c, AA_MCA_REG_SYNCGEN_HI_PERIOD, (link->bclk_ratio / 2u) - 1u);
    r |= CL_W(c, AA_MCA_REG_SYNCGEN_LO_PERIOD, ((link->bclk_ratio + 1u) / 2u) - 1u);
    r |= CL_W(c, AA_MCA_REG_MCLK_CONF, AA_MCA_MCLK_CONF_DIV1);
    return r ? -1 : 0;
}

int AaMcaPlanSenseClocksOn(const struct aa_link_config *link, struct aa_plan *plan)
{
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaConsumerAllowed(link))
        return -1;
    r |= CL_W(link->fe_cluster, AA_MCA_REG_SYNCGEN_MCLK_SEL, link->be_port + 6u + 1u); /* the port's pins */
    r |= CL_M(link->fe_cluster, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_SYNCGEN_EN, AA_MCA_SYNCGEN_EN);
    return r ? -1 : 0;
}

int AaMcaPlanSenseClocksOff(const struct aa_link_config *link, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaConsumerAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_SYNCGEN_EN, 0);
}

#ifdef AA_SPK_GUARD_TEST
int AaMcaPlanProviderFrameClock(const struct aa_link_config *link, int on, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaProviderAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_REG_SYNCGEN_STATUS, AA_MCA_SYNCGEN_EN, on ? AA_MCA_SYNCGEN_EN : 0u);
}
#endif

int AaMcaPlanRxArm(const struct aa_link_config *link, struct aa_plan *plan)
{
    uint32_t c, conf, st;
    int r = 0;

    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaTxAllowed(link))
        return -1;
    c = link->fe_cluster;
    conf = AA_MCA_RX_OFF + AA_MCA_RX_SERDES_CONF;
    st = AA_MCA_RX_OFF + AA_MCA_SERDES_STATUS;
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 0);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 7u << AA_MCA_CONF_SYNC_SEL_SHIFT);
    r |= CL_M(c, st, AA_MCA_SERDES_EN | AA_MCA_SERDES_RST, AA_MCA_SERDES_RST);
    r |= DELAY(50);
    r |= CL_X(c, st, AA_MCA_SERDES_RST);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, 0);
    r |= CL_M(c, conf, AA_MCA_CONF_SYNC_SEL_MASK, (c + 1u) << AA_MCA_CONF_SYNC_SEL_SHIFT);
    r |= DELAY(100);
    return r ? -1 : 0;
}

int AaMcaPlanRxRun(const struct aa_link_config *link, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaTxAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_RX_OFF + AA_MCA_SERDES_STATUS, AA_MCA_SERDES_EN | AA_MCA_SERDES_RST,
                AA_MCA_SERDES_EN);
}

int AaMcaPlanRxStop(const struct aa_link_config *link, struct aa_plan *plan)
{
    if (!plan)
        return -1;
    plan->count = 0;
    if (!AaTxAllowed(link))
        return -1;
    return CL_M(link->fe_cluster, AA_MCA_RX_OFF + AA_MCA_SERDES_STATUS, AA_MCA_SERDES_EN, 0);
}
