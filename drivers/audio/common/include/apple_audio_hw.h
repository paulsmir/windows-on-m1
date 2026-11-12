/*
 * J313 audio: portable, deterministic hardware planning helpers.
 *
 * Everything in this header is pure computation (no MMIO, no I2C, no OS):
 * the Windows driver executes the returned plans, and host tests compare the
 * plans against the reference sequences recorded in
 * docs/drivers/audio/DESIGN.md.  Register facts are cited per block; no code
 * was copied from GPL sources (see DESIGN.md "Licence boundary").
 */
#pragma once

#ifdef AA_KERNEL_MODE
#include <ntddk.h>
#ifndef AA_KERNEL_FIXED_WIDTH_TYPES
#define AA_KERNEL_FIXED_WIDTH_TYPES
typedef UCHAR uint8_t;
typedef USHORT uint16_t;
typedef ULONG uint32_t;
typedef ULONGLONG uint64_t;
typedef CHAR int8_t;
typedef SHORT int16_t;
typedef LONG int32_t;
typedef LONGLONG int64_t;
#endif
#else
#include <stddef.h>
#include <stdint.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------
 * NCO (numerically controlled oscillator), one channel per MCA cluster clock.
 * Register layout and divider encoding: m1n1 proxyclient/m1n1/hw/nco.py (MIT)
 * and the Asahi clk-apple-nco driver agree: CTRL(+0) bit31 enable, DIV(+4)
 * {coarse[12:2] = 11-bit Galois LFSR state, fine[1:0]}, INC1(+8), INC2(+0xc),
 * ACCINIT(+0x10).  Channel stride 0x4000.
 * ------------------------------------------------------------------------ */
#define AA_NCO_CHANNEL_STRIDE 0x4000u
#define AA_NCO_REG_CTRL 0x00u
#define AA_NCO_REG_DIV 0x04u
#define AA_NCO_REG_INC1 0x08u
#define AA_NCO_REG_INC2 0x0cu
#define AA_NCO_REG_ACCINIT 0x10u
#define AA_NCO_CTRL_ENABLE 0x80000000u
#define AA_NCO_ACCINIT_NEUTRAL 0x80000000u

struct aa_nco_regs {
    uint32_t div;
    uint32_t inc1;
    uint32_t inc2;
};

/* Returns 0 on success, -1 if fout cannot be produced from fin. */
int AaNcoCompute(uint64_t fin_hz, uint32_t fout_hz, struct aa_nco_regs *out);
/* Inverse: rate produced by a register triple, 0 when the triple is invalid. */
uint32_t AaNcoRate(uint64_t fin_hz, const struct aa_nco_regs *regs);

/* ------------------------------------------------------------------------
 * Register operation plans.
 * ------------------------------------------------------------------------ */
enum aa_op_kind {
    AA_OP_WRITE = 1,   /* *reg = value */
    AA_OP_MODIFY = 2,  /* *reg = (*reg & ~mask) | (value & mask) */
    AA_OP_DELAY_US = 3,/* busy-wait value microseconds */
    AA_OP_EXPECT_CLEAR = 4, /* (*reg & mask) must read 0, else fail closed */
    AA_OP_POLL_SET = 5      /* poll until (*reg & mask) == mask, timeout value us, else fail closed */
};

enum aa_block {
    AA_BLOCK_MCA_CLUSTER = 1, /* offset relative to MCA cluster base (stride 0x4000) */
    AA_BLOCK_MCA_SWITCH = 2,  /* offset relative to the MCA switch base (reg[1]) */
    AA_BLOCK_NCO = 3,         /* offset relative to the NCO block base */
    AA_BLOCK_CODEC = 4,       /* 16-bit paged codec register over I2C */
    AA_BLOCK_ADMAC = 5        /* offset relative to the ADMAC base */
};

struct aa_op {
    uint8_t kind;
    uint8_t block;
    uint8_t unit;    /* cluster number for MCA, channel for NCO, 0 otherwise */
    uint8_t reserved;
    uint32_t offset;
    uint32_t mask;
    uint32_t value;
};

#define AA_PLAN_MAX_OPS 48u

struct aa_plan {
    uint32_t count;
    struct aa_op ops[AA_PLAN_MAX_OPS];
};

/* ------------------------------------------------------------------------
 * MCA (multi-channel audio serial ports).  Cluster stride 0x4000 in reg[0],
 * DMA adapters in the switch block reg[1] at 0x8000*cluster (+0x4000 for B).
 * Facts: Asahi sound/soc/apple/mca.c register definitions and sequencing,
 * m1n1 proxyclient/m1n1/hw/mca.py (MIT).
 * ------------------------------------------------------------------------ */
#define AA_MCA_CLUSTER_STRIDE 0x4000u
#define AA_MCA_SWITCH_STRIDE 0x8000u
#define AA_MCA_NCLUSTERS 6u

#define AA_MCA_REG_STATUS 0x000u
#define AA_MCA_STATUS_MCLK_EN 0x1u
#define AA_MCA_REG_MCLK_CONF 0x004u
#define AA_MCA_MCLK_CONF_DIV1 0x100u /* DIV field [11:8] = 1 */
#define AA_MCA_REG_SYNCGEN_STATUS 0x100u
#define AA_MCA_SYNCGEN_EN 0x1u
#define AA_MCA_REG_SYNCGEN_MCLK_SEL 0x104u
#define AA_MCA_REG_SYNCGEN_HI_PERIOD 0x108u
#define AA_MCA_REG_SYNCGEN_LO_PERIOD 0x10cu
#define AA_MCA_REG_PORT_ENABLES 0x600u
#define AA_MCA_PORT_ENABLES_CLOCKS 0x6u
#define AA_MCA_PORT_ENABLES_TX_DATA 0x8u
#define AA_MCA_REG_PORT_CLOCK_SEL 0x604u
#define AA_MCA_REG_PORT_DATA_SEL 0x608u
#define AA_MCA_REG_INTSTATE 0x700u
#define AA_MCA_REG_INTMASK 0x704u

#define AA_MCA_RXA_OFF 0x200u
#define AA_MCA_TXA_OFF 0x300u
#define AA_MCA_RXB_OFF 0x400u
#define AA_MCA_TXB_OFF 0x500u
#define AA_MCA_TX_OFF AA_MCA_TXA_OFF /* playback serdes */
#define AA_MCA_RX_OFF AA_MCA_RXB_OFF /* capture serdes (Asahi USE_RXB_FOR_CAPTURE) */

#define AA_MCA_SERDES_STATUS 0x00u
#define AA_MCA_SERDES_EN 0x1u
#define AA_MCA_SERDES_RST 0x2u
#define AA_MCA_TX_SERDES_CONF 0x04u
#define AA_MCA_RX_SERDES_CONF 0x08u
#define AA_MCA_TX_SERDES_BITSTART 0x08u
#define AA_MCA_RX_SERDES_BITSTART 0x0cu
#define AA_MCA_TX_SERDES_SLOTMASK 0x0cu
#define AA_MCA_RX_SERDES_SLOTMASK 0x10u
#define AA_MCA_RX_SERDES_PORT 0x04u

#define AA_MCA_CONF_NCHANS_MASK 0xfu
#define AA_MCA_CONF_WIDTH_MASK 0x1f0u
#define AA_MCA_CONF_WIDTH_16 0x40u
#define AA_MCA_CONF_WIDTH_20 0x80u
#define AA_MCA_CONF_WIDTH_24 0xc0u
#define AA_MCA_CONF_WIDTH_32 0x100u
#define AA_MCA_CONF_BCLK_POL 0x400u
#define AA_MCA_CONF_UNK1 0x1000u
#define AA_MCA_CONF_UNK2 0x2000u
#define AA_MCA_CONF_UNK3 0x4000u
#define AA_MCA_CONF_NO_DATA_FEEDBACK 0x8000u
#define AA_MCA_CONF_SYNC_SEL_SHIFT 16u
#define AA_MCA_CONF_SYNC_SEL_MASK 0x70000u

#define AA_MCA_DMA_ADAPTER_TX_LSB_PAD_SHIFT 0u
#define AA_MCA_DMA_ADAPTER_TX_NCHANS_SHIFT 5u
#define AA_MCA_DMA_ADAPTER_RX_MSB_PAD_SHIFT 8u
#define AA_MCA_DMA_ADAPTER_RX_NCHANS_SHIFT 13u
#define AA_MCA_DMA_ADAPTER_NCHANS_SHIFT 20u

/*
 * One I2S/TDM link: a frontend cluster (its SERDES, SYNCGEN and NCO clock)
 * routed to a backend port (the pins).  The headphone link on J313 is
 * frontend cluster 0 -> port 2 (Asahi t8103-j313.dts dai-link@1 + macaudio
 * Primary FE), I2S, MCA is clock provider, inverted bit clock and frame
 * (SND_SOC_DAIFMT_I2S | CBC_CFC | IB_IF), 64 BCLK per frame.
 */
struct aa_link_config {
    uint8_t fe_cluster;     /* 0..5 */
    uint8_t be_port;        /* 0..5 */
    uint8_t channels;       /* active channels, 1..4 for the DMA adapter */
    uint8_t slots;          /* TDM slots per frame */
    uint8_t slot_width;     /* 16/20/24/32 */
    uint8_t sample_width;   /* container bits seen by DMA (32 for Windows 24-in-32) */
    uint16_t bclk_ratio;    /* BCLK per frame */
    uint32_t sample_rate;
    uint32_t slot_mask;     /* active slots */
    uint64_t nco_fin_hz;    /* NCO reference (ADT /arm-io clock-frequencies) */
};

/*
 * Stage-1 speaker interlock by construction: the J313 speaker amplifiers sit
 * on MCA ports 0 and 1 (t8103-j313.dts dai-link@0).  Every TX plan refuses a
 * backend port in this mask; only the separately reviewed speaker module may
 * build speaker plans (it does not exist in stage 1).
 */
#define AA_J313_SPEAKER_PORT_MASK 0x3u
#define AA_J313_HEADPHONE_FE_CLUSTER 0u
#define AA_J313_HEADPHONE_BE_PORT 2u

/* NCO channel feeding a cluster: clusters 0..4 -> NCO 0..4, cluster 5 -> NCO 4
 * (t8103.dtsi mca clocks = <&nco 0> .. <&nco 4>, <&nco 4>). */
uint32_t AaMcaNcoChannel(uint32_t cluster);

int AaMcaLinkValid(const struct aa_link_config *link);
uint32_t AaMcaNcoRate(const struct aa_link_config *link);
/* BE startup + FE hw_params for playback (no clocks running yet). */
int AaMcaPlanTxConfigure(const struct aa_link_config *link, struct aa_plan *plan);
/* BE prepare: start the frontend clocks (call after the NCO channel is enabled). */
int AaMcaPlanClocksOn(const struct aa_link_config *link, struct aa_plan *plan);
/* Early trigger + trigger for TX; ADMAC must be started between the two halves:
 * plan "arm" ends after the 100 us settle, plan "run" sets SERDES EN. */
int AaMcaPlanTxArm(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanTxRun(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanTxStop(const struct aa_link_config *link, struct aa_plan *plan);
/* BE shutdown: port clocks/data off, then FE clocks off. */
int AaMcaPlanTxShutdown(const struct aa_link_config *link, struct aa_plan *plan);

/* ------------------------------------------------------------------------
 * ADMAC channel numbering: dma-names in t8103.dtsi are tx0a, rx0a, tx0b,
 * rx0b, tx1a, ... -> channel = 4*cluster + {0 txa, 1 rxa, 2 txb, 3 rxb}.
 * ------------------------------------------------------------------------ */
uint32_t AaAdmacTxChannel(uint32_t cluster);
uint32_t AaAdmacRxChannel(uint32_t cluster); /* RXB, matching AA_MCA_RX_OFF */

/* ------------------------------------------------------------------------
 * Apple GPIO pin registers (one 32-bit word per pin at base + 4*pin).
 * Bit 0 output data; mode [3:1] (1 = output).  Same encoding as
 * drivers/apple-input/windows/include/apple_input_hw.h.
 * ------------------------------------------------------------------------ */
uint32_t AaGpioPinOffset(uint32_t pin);
uint32_t AaGpioOutputValue(uint32_t current, int high);


/* ------------------------------------------------------------------------
 * ADMAC (audio DMA controller, SIO DART stream 2).  Facts: Asahi
 * drivers/dma/apple-admac.c register map and m1n1 proxyclient hw/admac.py.
 * Per-channel block at 0x8000 + 0x200*ch; descriptor/report FIFOs at 0x10000
 * (+0x4000 for odd channels); TX/RX start/stop bit = ch/2.
 * ------------------------------------------------------------------------ */
#define AA_ADMAC_REG_TX_START 0x0000u
#define AA_ADMAC_REG_TX_STOP 0x0004u
#define AA_ADMAC_REG_RX_START 0x0008u
#define AA_ADMAC_REG_RX_STOP 0x000cu
#define AA_ADMAC_REG_TX_INTSTATE(idx) (0x0030u + (idx) * 4u)
#define AA_ADMAC_REG_GLOBAL_INTSTATE(idx) (0x0050u + (idx) * 4u)
#define AA_ADMAC_REG_TX_SRAM_SIZE 0x0094u
#define AA_ADMAC_REG_RX_SRAM_SIZE 0x0098u
#define AA_ADMAC_REG_CHAN_CTL(ch) (0x8000u + (ch) * 0x200u)
#define AA_ADMAC_CHAN_CTL_RST_RINGS 0x1u
#define AA_ADMAC_REG_CHAN_INTSTATUS(ch, idx) (0x8010u + (ch) * 0x200u + (idx) * 4u)
#define AA_ADMAC_REG_CHAN_INTMASK(ch, idx) (0x8020u + (ch) * 0x200u + (idx) * 4u)
#define AA_ADMAC_REG_BUS_WIDTH(ch) (0x8040u + (ch) * 0x200u)
#define AA_ADMAC_REG_CARVEOUT(ch) (0x8050u + (ch) * 0x200u)
#define AA_ADMAC_REG_FIFOCTL(ch) (0x8054u + (ch) * 0x200u)
#define AA_ADMAC_REG_RESIDUE(ch) (0x8064u + (ch) * 0x200u)
#define AA_ADMAC_REG_DESC_RING(ch) (0x8070u + (ch) * 0x200u)
#define AA_ADMAC_REG_REPORT_RING(ch) (0x8074u + (ch) * 0x200u)
#define AA_ADMAC_REG_DESC_WRITE(ch) (0x10000u + ((ch) / 2u) * 4u + ((ch) & 1u) * 0x4000u)
#define AA_ADMAC_REG_REPORT_READ(ch) (0x10100u + ((ch) / 2u) * 4u + ((ch) & 1u) * 0x4000u)
#define AA_ADMAC_RING_EMPTY 0x100u
#define AA_ADMAC_RING_FULL 0x200u
#define AA_ADMAC_RING_ERR 0x400u
#define AA_ADMAC_STATUS_DESC_DONE 0x1u
#define AA_ADMAC_STATUS_ERR 0x40u
#define AA_ADMAC_DESC_NOTIFY 0x10000u
#define AA_ADMAC_SRAM_BLOCK 2048u
#define AA_ADMAC_NCHANNELS 24u

/* Channel setup for a cyclic stream: rings reset, SRAM carveout block,
 * bus width (word bytes 1/2/4, frame words 1/2/4), FIFO limit/threshold. */
int AaAdmacPlanChannelSetup(uint32_t ch, uint32_t word_bytes, uint32_t frame_words,
                            uint32_t carveout_block, uint32_t sram_size, struct aa_plan *plan);
/* Clear + unmask DESC_DONE|ERR on irq_index, then set the start bit. */
int AaAdmacPlanStart(uint32_t ch, uint32_t irq_index, struct aa_plan *plan);
int AaAdmacPlanStop(uint32_t ch, struct aa_plan *plan);
/* The four words pushed into DESC_WRITE for one period. */
int AaAdmacDescriptor(uint64_t iova, uint32_t len, uint32_t words[4]);

/* ------------------------------------------------------------------------
 * Apple (PA Semi derived) I2C controller, i2c1 @0x235014000 and
 * i2c3 @0x23501c000 on J313.  Facts: m1n1 src/i2c.c (MIT) and the Asahi
 * i2c-pasemi driver: MTXFIFO(+0) words {bit10 READ, bit9 STOP, bit8 START,
 * [7:0] data/len}, MRXFIFO(+4) bit8 EMPTY, SMSTA(+0x14) bit28 XIP, bit27 XEN,
 * bit25 JMD, bit24 JAM, bit23 MTO, bit22 MTA, bit21 MTN, CTL(+0x1c) bit10 MRR,
 * bit9 MTR, bit8 UJM, [7:0] clock divider = ceil(ref / (16 * bus)).
 * ------------------------------------------------------------------------ */
#define AA_I2C_REG_MTXFIFO 0x00u
#define AA_I2C_REG_MRXFIFO 0x04u
#define AA_I2C_REG_SMSTA 0x14u
#define AA_I2C_REG_IMASK 0x18u
#define AA_I2C_REG_CTL 0x1cu
#define AA_I2C_TX_READ 0x400u
#define AA_I2C_TX_STOP 0x200u
#define AA_I2C_TX_START 0x100u
#define AA_I2C_RX_EMPTY 0x100u
#define AA_I2C_SMSTA_XIP 0x10000000u
#define AA_I2C_SMSTA_XEN 0x08000000u
#define AA_I2C_SMSTA_ERRORS 0x03e00000u /* JMD JAM MTO MTA MTN */
#define AA_I2C_CTL_MRR 0x400u
#define AA_I2C_CTL_MTR 0x200u
#define AA_I2C_CTL_UJM 0x100u
#define AA_I2C_REF_HZ 24000000u /* clkref, t8103.dtsi */
#define AA_I2C_MAX_WRITE 16u

/* Controller reset/configure value, 0 if bus_hz is out of range. */
uint32_t AaI2cCtlValue(uint32_t ref_hz, uint32_t bus_hz);
/* FIFO words for one write transaction (START|addr<<1, data..., last|STOP).
 * Returns the number of words, 0 on invalid input. */
uint32_t AaI2cEncodeWrite(uint8_t addr7, const uint8_t *data, uint32_t len, uint32_t *words,
                          uint32_t max_words);
/* FIFO words for a register read: START|addr<<1, reg, START|addr<<1|1,
 * READ|STOP|len (m1n1 i2c_smbus_read semantics).  Returns word count. */
uint32_t AaI2cEncodeRegRead(uint8_t addr7, uint8_t reg, uint32_t len, uint32_t *words,
                            uint32_t max_words);

#ifdef __cplusplus
}
#endif
