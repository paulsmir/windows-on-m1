/*
 * Apple-silicon audio: portable, deterministic hardware planning helpers.
 * Part/block logic only; every machine or SoC number comes from the
 * generated machine table (apple_audio_machine.h).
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

#define AA_OP_POLL_INTERVAL_US 250u

enum aa_block {
    AA_BLOCK_MCA_CLUSTER = 1, /* offset relative to MCA cluster base (stride 0x4000) */
    AA_BLOCK_MCA_SWITCH = 2,  /* offset relative to the MCA switch base (reg[1]) */
    AA_BLOCK_NCO = 3,         /* offset relative to the NCO block base */
    AA_BLOCK_CODEC = 4,       /* 16-bit paged codec register over I2C */
    AA_BLOCK_ADMAC = 5,       /* offset relative to the ADMAC base */
    AA_BLOCK_DART = 6,        /* offset relative to the audio DART base */
    AA_BLOCK_AMP = 7          /* 8-bit amplifier register over I2C, unit = amp index */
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
 * routed to a backend port (the pins).  Format is the Apple codec link
 * (Asahi macaudio): I2S, MCA is clock provider, inverted bit clock and frame
 * (SND_SOC_DAIFMT_I2S | CBC_CFC | IB_IF).  Built from the machine table by
 * AaMachineHeadphoneLink(); callers never fill cluster/port numbers.
 */
struct aa_link_config {
    uint8_t fe_cluster;     /* 0..5 */
    uint8_t be_port;        /* 0..5: the first backend port (RX port select, single-port links) */
    uint8_t channels;       /* active channels, 1..4 for the DMA adapter */
    uint8_t slots;          /* TDM slots per frame */
    uint8_t slot_width;     /* 16/20/24/32 */
    uint8_t sample_width;   /* container bits seen by DMA (32 for Windows 24-in-32) */
    uint16_t bclk_ratio;    /* BCLK per frame */
    uint32_t sample_rate;
    uint32_t slot_mask;     /* active slots */
    uint64_t nco_fin_hz;    /* NCO reference (ADT /arm-io clock-frequencies) */
    uint8_t nco_channel;    /* NCO feeding fe_cluster (SoC table) */
    uint8_t nclusters;      /* MCA clusters on this SoC */
    uint8_t forbidden_port_mask; /* ports of the machine's OTHER link: every plan refuses them */
    uint8_t be_port_mask;   /* backend ports driven by this link (bit per port; be_port is always included).
                             * Headphones: the one jack port.  Speakers (Asahi macaudio, the DT "Speakers" link:
                             * cpu = mca 0, mca 1): ports 0 and 1, both fed by the one FE (mca_be_startup). */
    uint32_t max_bclk_hz;   /* codec/amp bit-clock ceiling */
    uint8_t consumer;       /* 1: the FE takes BCLK/FSYNC from be_port's pins (Linux mca.c consumer FE: no port
                             * register, no NCO, no FE clock output) - only the AaMcaPlanSense* plans and the
                             * shared RX arm/run/stop accept it; every provider plan refuses it, and the sense
                             * plans refuse a provider link.  0 for the headphone and speaker links. */
};

int AaMcaLinkValid(const struct aa_link_config *link);
uint32_t AaMcaNcoRate(const struct aa_link_config *link);
/* The ports a link drives: be_port_mask | (1 << be_port); 0 for an invalid link. */
uint32_t AaMcaLinkPorts(const struct aa_link_config *link);
/* BE startup (every port of the link) + FE hw_params for playback (no clocks running yet). */
int AaMcaPlanTxConfigure(const struct aa_link_config *link, struct aa_plan *plan);
/* BE prepare: start the frontend clocks (call after the NCO channel is enabled). */
int AaMcaPlanClocksOn(const struct aa_link_config *link, struct aa_plan *plan);
/* Early trigger + trigger for TX; ADMAC must be started between the two halves:
 * plan "arm" ends after the 100 us settle, plan "run" sets SERDES EN. */
int AaMcaPlanTxArm(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanTxRun(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanTxStop(const struct aa_link_config *link, struct aa_plan *plan);
/* FE clocks off, then BE shutdown: every port's data and clocks off. */
int AaMcaPlanTxShutdown(const struct aa_link_config *link, struct aa_plan *plan);

/* Capture on the same link (Asahi mca.c, RX on SERDES B): RX conf with
 * NO_DATA_FEEDBACK, slot masks, RX port select = this BE port, DMA adapter B,
 * port clocks (idempotent with TX).  Speaker ports are refused like TX. */
int AaMcaPlanRxConfigure(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanRxArm(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanRxRun(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanRxStop(const struct aa_link_config *link, struct aa_plan *plan);

/*
 * Speaker V/I sense capture (stage 1, SENSE_CAPTURE_STAGE0.md section 0): a consumer link (link->consumer)
 * whose FE cluster records the amps' sense slots from the speaker link's port pins.  Linux mca.c consumer
 * path: no port register (mca_be_startup / mca_be_prepare return early for a non-provider FE).
 *   Configure: mca_fe_set_fmt (I2S, IB_IF: BCLK_POL clear, bit start 1 on TXA and RXB) + mca_fe_hw_params for
 *              capture (RXB SERDES format with SYNC_SEL = cluster + 1, slot masks, RX_SERDES_PORT = the link's
 *              ports, DMA adapter B, FSYNC periods, MCLK divider; no NCO rate - its channel is never enabled).
 *   ClocksOn:  mca_fe_prepare (consumer): SYNCGEN_MCLK_SEL = first port + 7, SYNCGEN_EN.
 *   ClocksOff: mca_fe_hw_free (consumer): SYNCGEN_EN off.
 * Arm / run / stop are the shared RX plans above (the FE's RXB).
 */
int AaMcaPlanSenseConfigure(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanSenseClocksOn(const struct aa_link_config *link, struct aa_plan *plan);
int AaMcaPlanSenseClocksOff(const struct aa_link_config *link, struct aa_plan *plan);
#ifdef AA_SPK_GUARD_TEST
/* Guard checkpoint 3: SYNCGEN_EN of a provider FE off or on, no other register. */
int AaMcaPlanProviderFrameClock(const struct aa_link_config *link, int on, struct aa_plan *plan);
#endif

/* ------------------------------------------------------------------------
 * Apple GPIO pin registers (one 32-bit word per pin at base + 4*pin).
 * Bit 0 output data; mode [3:1] (1 = output).  Same encoding as
 * drivers/apple-input/windows/include/apple_input_hw.h.
 * ------------------------------------------------------------------------ */
uint32_t AaGpioPinOffset(uint32_t pin);
uint32_t AaGpioOutputValue(uint32_t current, int high);


/* ------------------------------------------------------------------------
 * ADMAC (audio DMA controller behind a DART; stream from the machine table).
 * Facts: Asahi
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

/* FIFO limit in bytes for a bus word size (the value programmed into
 * FIFOCTL and reported to ACX as the hardware FIFO). */
#define AA_ADMAC_FIFO_LIMIT_WORDS 0x30u
#define AA_ADMAC_FIFO_THRESHOLD_WORDS 0x18u
uint32_t AaAdmacFifoBytes(uint32_t word_bytes);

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
 * RT packet ring shared by every direction (ACX RT packet model):
 * AA_RT_RING_PACKETS packets per stream, each in its own IOVA slot.  The slot
 * size comes from the machine's DMA window split for the two headphone-link
 * directions (render slots 0..1, capture 2..3: the hardware-proven layout,
 * EXP2743-2748, unchanged); the speaker direction's slots 4..5 follow the
 * window directly (IOVA base 0x100000: 0x200000 and 0x240000), inside the same DART L2
 * table (one L1 entry covers 32 MiB, apple_dart.h).  The ADMAC
 * descriptor length is the ACX packet size, never the 16 KiB-rounded
 * allocation; positions count completed packets.
 * ------------------------------------------------------------------------ */
#define AA_RT_RING_PACKETS 2u
/* Headphone-link stream format: the one source for channels, container
 * size and frame size (ACX formats, ADMAC bus width/frame, codec ASP slots,
 * MCA sample_width all derive from these). */
#define AA_HP_CHANNELS 2u
#define AA_HP_CONTAINER_BYTES 4u
#define AA_HP_FRAME_BYTES (AA_HP_CHANNELS * AA_HP_CONTAINER_BYTES)
/* Speaker render stream format (SPEAKER_STAGE3 5b: 2 channels at 48 kHz, the rate the protection
 * alphas are computed for; 32-bit containers in 32-bit TDM slots, the TAS2770 RX word length).  The
 * same frame as the headphone link, so every RT computation shares one frame size. */
#define AA_SPK_CHANNELS 2u
#define AA_SPK_CONTAINER_BYTES 4u
#define AA_SPK_FRAME_BYTES (AA_SPK_CHANNELS * AA_SPK_CONTAINER_BYTES)
#define AA_SPK_RATE 48000u
#define AA_RT_DIRS 3u
#define AA_RT_HP_DIRS 2u /* directions of the headphone link: the window split (slot size) */
enum aa_rt_dir { AA_RT_RENDER = 0, AA_RT_CAPTURE = 1, AA_RT_SPEAKER = 2, AA_RT_SENSE = 3 };
/* AA_RT_SENSE is not an RT direction (no ACX stream, not counted in AA_RT_DIRS): the speaker V/I sense capture
 * (stage 1, diagnostic) has its own two DMA chunks of AA_SENSE_CHUNK_FRAMES frames of 4 x 16-bit samples
 * (L I, L V, R I, R V), one per IOVA slot after the speaker's (AaRtIovaOffset), RX SRAM block 1. */
#define AA_SENSE_CHANNELS 4u
#define AA_SENSE_SAMPLE_BYTES 2u
#define AA_SENSE_FRAME_BYTES (AA_SENSE_CHANNELS * AA_SENSE_SAMPLE_BYTES)
#define AA_SENSE_CHUNK_FRAMES 2400u /* 50 ms at 48 kHz: 50 periods of 1 kHz */
#define AA_SENSE_CHUNK_BYTES (AA_SENSE_CHUNK_FRAMES * AA_SENSE_FRAME_BYTES)
/* ADMAC SRAM carve-out block of a direction's channel (Linux apple-admac.c admac_alloc_sram_carveout:
 * TX and RX have separate SRAMs of 2 KiB blocks, one block per channel).  Headphone TX and capture RX
 * keep block 0 of their SRAM (hardware-proven); the speaker TX channel takes TX block 1.  0xffffffff for
 * an unknown direction. */
uint32_t AaRtAdmacCarveoutBlock(enum aa_rt_dir dir);

/* Validates an ACX packet size: non-zero, whole frames, 4-byte multiple,
 * fits one IOVA slot (AaRtSlotBytes). */
int AaRtPacketValid(uint32_t packet_bytes, uint32_t frame_bytes, uint32_t window_bytes);
/*
 * ACX RT packet layout (EXP2739: the engine asked for one packet and 0.1.12.5 refused it).  MS Learn
 * EVT_ACX_STREAM_ALLOCATE_RTPACKETS: PacketCount 1 (timer-driven) or 2 (event-driven); a single packet is one
 * page-aligned buffer at offset 0.  The ADMAC ring always has AA_RT_RING_PACKETS descriptors:
 *   - count 2: descriptor i = ACX packet i (own buffer, offset 0), length packet_bytes;
 *   - count 1: both descriptors in the one buffer: halves (offset 0 and packet/2) when the half is a whole number
 *     of frames and 4-byte aligned, else the whole buffer twice (offset 0).
 * Returns the descriptor length (0 = invalid count or packet), and the number of driver buffers in *buffers.
 */
uint32_t AaRtChunkBytes(uint32_t count, uint32_t packet_bytes, uint32_t frame_bytes, uint32_t window_bytes,
                        uint32_t *buffers);
/* Buffer index and byte offset of ring descriptor `ring` (0..AA_RT_RING_PACKETS-1). */
void AaRtDescriptor(uint32_t count, uint32_t ring, uint32_t packet_bytes, uint32_t chunk_bytes, uint32_t *buffer,
                    uint32_t *offset);
/* IOVA slot size for a window (window / (headphone dirs * packets)), 16 KiB multiple or 0. */
uint32_t AaRtSlotBytes(uint32_t window_bytes);
/* Bytes of IOVA space from the window base that the slots of every direction cover (0 if invalid). */
uint64_t AaRtIovaSpan(uint32_t window_bytes);
/* IOVA offset (from the window base) for a direction's packet: slot dir * packets + packet. */
int AaRtIovaOffset(enum aa_rt_dir dir, uint32_t packet, uint32_t window_bytes, uint64_t *offset);
/* S-RING test build only: the speaker packet at another device address.  NORMAL = AaRtIovaOffset, FREE = the first
 * two slots after the sense chunks (no other user), HEADPHONE = the render slots.  -1 for any other place. */
enum aa_spk_place { AA_SPK_PLACE_NORMAL = 0, AA_SPK_PLACE_FREE = 1, AA_SPK_PLACE_HEADPHONE = 2 };
int AaRtSpeakerTestOffset(uint32_t place, uint32_t packet, uint32_t window_bytes, uint64_t *offset);
/* Ring index of the packet the n-th completion belongs to. */
uint32_t AaRtPacketIndex(uint64_t completion);
/* Frames moved after `completed` packets. */
uint64_t AaRtPositionFrames(uint64_t completed, uint32_t packet_bytes, uint32_t frame_bytes);
/*
 * Position inside the cyclic ring from the ADMAC channel residue (Linux drivers/dma/apple-admac.c
 * admac_cyclic_read_residue, the source of the Asahi PCM pointer).  The caller reads, in this order and under the
 * lock that serialises the drain: REPORT_RING (ring1), RESIDUE (res1), REPORT_RING (ring2), RESIDUE (res2).
 * RESIDUE = bytes left in the descriptor being transferred; REPORT_RING occupancy = completions not yet drained.
 * Race rule (Linux): res2 > res1 means a descriptor load happened between the reads, so the pending count is
 * occupancy(ring1) + 1; otherwise occupancy(ring2).  Position = (completed + pending + 1) * chunk - res2.
 * Accepted only when res2 <= chunk, the ring value decodes, and the result lies within
 * [completed * chunk, (completed + in_flight) * chunk]: the DMA cannot be past the descriptors pushed so far
 * (`in_flight` = descriptors queued beyond the drained ones; this driver keeps 2, Linux up to 4).
 * The returned linear byte position is never below the previous one (monotonic clamp); a value that would go
 * backwards or fails a check is a reject: the chunk-step position completed * chunk is used instead (still clamped),
 * and after AA_RT_POS_REJECT_LIMIT rejects the residue path is disabled until the next reset (Prepare).
 */
#define AA_RT_POS_REJECT_LIMIT 8u
#define AA_ADMAC_RING_WRITE_SLOT 0x3u   /* bits 1:0 */
#define AA_ADMAC_RING_READ_SLOT 0x30u   /* bits 5:4 */
enum aa_rt_pos_path {
    AA_RT_POS_RESIDUE = 0,  /* residue accepted */
    AA_RT_POS_CHUNK = 1,    /* no registers (stopped) or the residue path is disabled: chunk-step */
    AA_RT_POS_REJ_RANGE = 2,/* reject: residue > chunk, ring undecodable, or outside the pushed descriptors */
    AA_RT_POS_REJ_BACK = 3, /* reject: below the previous position */
    AA_RT_POS_HOLD = 4,     /* after a DMA restart (Pause -> Run replays from the chunk boundary): held at the
                             * previous position until the residue passes it; not a reject */
};
struct aa_rt_pos_state {
    uint64_t last_bytes;    /* last reported linear byte position */
    uint32_t rejects;       /* REJ_RANGE + REJ_BACK */
    uint32_t back;          /* REJ_BACK only */
    uint32_t disabled;      /* 1 after AA_RT_POS_REJECT_LIMIT rejects */
    uint32_t hold;          /* 1 from AaRtPosRestart until a residue position reaches last_bytes */
};
struct aa_rt_pos_regs {
    uint32_t ring1, res1, ring2, res2;
};
void AaRtPosReset(struct aa_rt_pos_state *s);
/* The DMA was restarted at a chunk boundary (Run after Pause): positions below last_bytes are held, not rejects. */
void AaRtPosRestart(struct aa_rt_pos_state *s);
/* Report-ring occupancy (Linux admac_ring_noccupied_slots); -1 when neither slot difference nor FULL/EMPTY decode. */
int AaAdmacRingOccupied(uint32_t ring);
/* Linear byte position; `regs` NULL = no register read (stream stopped).  *path = enum aa_rt_pos_path. */
uint64_t AaRtPositionBytes(struct aa_rt_pos_state *s, uint64_t completed, uint32_t chunk_bytes, uint32_t in_flight,
                           const struct aa_rt_pos_regs *regs, uint32_t *path);
/* Capture: last fully captured packet number; -1 when none yet. */
int AaRtLastCapturePacket(uint64_t completed, uint32_t *last);
/* QPC at the first sample of a packet that completed at completion_qpc. */
uint64_t AaRtPacketStartQpc(uint64_t completion_qpc, uint32_t packet_bytes, uint32_t frame_bytes,
                            uint32_t sample_rate, uint64_t qpc_hz);

/* ------------------------------------------------------------------------
 * Apple (PA Semi derived) I2C controller (instances and bases come from the
 * machine table).  Facts: m1n1 src/i2c.c (MIT) and the Asahi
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
#define AA_I2C_CTL_EN 0x800u   /* Linux i2c-pasemi-core.c CTL_EN BIT(11), set for REG_REV >= 6 */
#define AA_I2C_CTL_MRR 0x400u
#define AA_I2C_CTL_MTR 0x200u
#define AA_I2C_CTL_UJM 0x100u
#define AA_I2C_REG_REV 0x28u   /* Linux REG_REV: hw_rev, read once at init */
#define AA_I2C_REV_NEEDS_EN 6u
#define AA_I2C_MAX_WRITE 16u

/* Controller reset/configure value, 0 if bus_hz is out of range. */
/* CTL for the clock divider ceil(ref / (16 * bus)) and the controller revision `rev` (REG_REV):
 * MTR | MRR | UJM | div, plus CTL_EN when rev >= 6 (Linux pasemi_reset).  0 = divider out of range. */
uint32_t AaI2cCtlValue(uint32_t ref_hz, uint32_t bus_hz, uint32_t rev);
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
