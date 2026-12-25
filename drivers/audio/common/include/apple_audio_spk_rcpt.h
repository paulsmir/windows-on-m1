/*
 * SpkLinkRcpt (receipts package after EXP2770, docs/drivers/audio/FIRST_SOUND_EXP2770_ANALYSIS.md section 5.1):
 * the speaker link's hardware state as written and as read back - the FE cluster, its ports and the
 * headphone port for contrast, the DMA adapters, the FE's NCO channel, the speaker ADMAC channel and the SRAM
 * sizes, the audio DART stream, the speaker slots' page entries and the descriptors pushed.
 *
 * Diagnostic only: no decision reads it, and nothing here writes hardware.  The entry list is computed from the
 * machine table (roles, clusters, ports, channel, DART stream), the "written" columns are echoed from the plans
 * the driver executed (AaSlrEcho: the last WRITE wins, MODIFY masks accumulate), the "read" column is filled by
 * the driver at its capture points.  Fixed order, published as REG_BINARY (d0-receipt-decode.ps1).
 */
#pragma once

#include "apple_audio_hw.h"
#include "apple_audio_machine.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AA_SLR_VERSION 2u /* v2 (after EXP2772): + the second page of slot 4, NCO 0's control word */
#define AA_SLR_NOT_READ 0xffffffffu

enum aa_slr_point { AA_SLR_NONE = 0, AA_SLR_PREPARE = 1, AA_SLR_START = 2, AA_SLR_PERIODIC = 3, AA_SLR_STOP = 4 };
/* flags of the header */
#define AA_SLR_F_LINK 0x1u    /* the speaker link was up (SpkLinkValid) */
#define AA_SLR_F_GRANT 0x2u   /* the device model's DMA grant was held */
#define AA_SLR_F_RUNNING 0x4u /* the speaker data ran */

enum aa_slr_id {
    /* FE cluster (speaker link) */
    AA_SLR_FE_STATUS = 0, AA_SLR_FE_MCLK_CONF, AA_SLR_FE_SYNCGEN_STATUS, AA_SLR_FE_SYNCGEN_MCLK_SEL,
    AA_SLR_FE_SYNCGEN_HI, AA_SLR_FE_SYNCGEN_LO, AA_SLR_FE_TX_STATUS, AA_SLR_FE_TX_CONF, AA_SLR_FE_TX_BITSTART,
    AA_SLR_FE_TX_MASK0, AA_SLR_FE_TX_MASK1, AA_SLR_FE_TX_MASK2, AA_SLR_FE_TX_MASK3, AA_SLR_FE_RX_CONF,
    AA_SLR_FE_RX_BITSTART, AA_SLR_FE_INTSTATE, AA_SLR_FE_INTMASK,
    /* ports: the speaker link's first and second port, then the headphone port (contrast) */
    AA_SLR_P0_ENABLES, AA_SLR_P0_CLOCK_SEL, AA_SLR_P0_DATA_SEL,
    AA_SLR_P1_ENABLES, AA_SLR_P1_CLOCK_SEL, AA_SLR_P1_DATA_SEL,
    AA_SLR_HP_ENABLES, AA_SLR_HP_CLOCK_SEL, AA_SLR_HP_DATA_SEL,
    /* switch: DMA adapters A/B of the speaker FE, A of the headphone FE (contrast) */
    AA_SLR_SW_FE_A, AA_SLR_SW_FE_B, AA_SLR_SW_HP_A,
    /* the speaker FE's NCO channel */
    AA_SLR_NCO_CTRL, AA_SLR_NCO_DIV, AA_SLR_NCO_INC1, AA_SLR_NCO_INC2, AA_SLR_NCO_ACCINIT,
    /* ADMAC: SRAM sizes, the speaker channel, the IRQ index's global state */
    AA_SLR_AD_TX_SRAM, AA_SLR_AD_RX_SRAM, AA_SLR_AD_CHAN_CTL, AA_SLR_AD_INTSTATUS, AA_SLR_AD_INTMASK,
    AA_SLR_AD_BUS_WIDTH, AA_SLR_AD_CARVEOUT, AA_SLR_AD_FIFOCTL, AA_SLR_AD_RESIDUE, AA_SLR_AD_DESC_RING,
    AA_SLR_AD_REPORT_RING, AA_SLR_AD_GLOBAL_INTSTATE,
    /* the audio DART stream */
    AA_SLR_DART_ENABLED, AA_SLR_DART_TCR, AA_SLR_DART_TTBR0, AA_SLR_DART_CONFIG,
    /* page entries of the speaker slots (memory: low and high word) */
    AA_SLR_PTE0_LO, AA_SLR_PTE0_HI, AA_SLR_PTE1_LO, AA_SLR_PTE1_HI,
    /* the two ring descriptors last pushed on the speaker channel (written only) */
    AA_SLR_DESC0_IOVA, AA_SLR_DESC0_LEN, AA_SLR_DESC1_IOVA, AA_SLR_DESC1_LEN,
    /* v2: the second 16 KiB page of the first speaker slot (a one-packet ring of more than 16 KiB spans it), and
     * the headphone FE's NCO control word beside the speaker NCO's (EXP2772: NCO 1 CTRL read 0x80300000) */
    AA_SLR_PTE0B_LO, AA_SLR_PTE0B_HI, AA_SLR_NCO0_CTRL,
    AA_SLR_N
};

enum aa_slr_kind { AA_SLR_K_MMIO = 0, AA_SLR_K_PTE_LO = 1, AA_SLR_K_PTE_HI = 2, AA_SLR_K_DESC = 3, AA_SLR_K_NONE = 4 };

struct aa_slr_entry {
    uint32_t addr;     /* physical address (low 32 bits); the IOVA for a page entry; 0 for a descriptor */
    uint32_t written;  /* value written by the executed plans (last write; MODIFY: merged) */
    uint32_t mask;     /* bits written (0xffffffff WRITE, the MODIFY masks, 0 = not written) */
    uint32_t read;     /* read back at the capture point (AA_SLR_NOT_READ when not read: see read_ok) */
};

/* The published receipt (SpkLinkRcpt): 40 + 61 x 16 = 1016 bytes (the glue appends the instance trailer). */
struct aa_spk_link_rcpt {
    uint32_t version;  /* AA_SLR_VERSION */
    uint32_t point;    /* enum aa_slr_point of the last capture */
    uint32_t seq;      /* captures so far */
    uint32_t flags;    /* AA_SLR_F_* at the last capture */
    uint32_t count;    /* AA_SLR_N */
    uint32_t skipped;  /* entries not readable at the last capture (unmapped, no grant) */
    uint32_t echoes;   /* plans echoed */
    uint32_t echo_failed; /* plans executed before the layout existed (not recorded) */
    uint32_t read_ok[2];  /* bit i (entry i, word i / 32): read at the last capture (0xffffffff is a real value) */
    struct aa_slr_entry e[AA_SLR_N];
};

/* Where the driver reads an entry (not published). */
struct aa_slr_src {
    uint8_t kind;      /* enum aa_slr_kind */
    uint8_t role;      /* enum aa_mmio_role (MMIO) */
    uint8_t index;     /* page entry: the packet; descriptor: 0..3 */
    uint8_t reserved;
    uint32_t offset;   /* MMIO: offset inside the role's range; page entry: the IOVA */
};

/* Fills the entry addresses and sources for a machine and its speaker TX channel; written/mask zero, read
 * AA_SLR_NOT_READ.  -1 when the machine has no speakers or headphone link. */
int AaSlrLayout(const struct aa_machine *m, uint32_t admac_ch, struct aa_spk_link_rcpt *r,
                struct aa_slr_src src[AA_SLR_N]);
/* Records the writes of one executed plan into the matching entries (MCA cluster / switch / NCO / ADMAC / DART
 * blocks; other ops and unlisted registers are ignored). */
void AaSlrEcho(struct aa_spk_link_rcpt *r, const struct aa_slr_src src[AA_SLR_N], const struct aa_plan *plan);
/* Records a value the driver wrote outside a plan (descriptor words). */
void AaSlrEchoWord(struct aa_spk_link_rcpt *r, uint32_t id, uint32_t value);
/* Records a page entry written for one IOVA page into the entries of that page (low and high word). */
void AaSlrEchoPte(struct aa_spk_link_rcpt *r, const struct aa_slr_src src[AA_SLR_N], uint32_t iova, uint64_t pte);

/*
 * SpkPcmRcpt v2 (section 5.3; EXP2774 correction): the words the speaker DMA fetched, analysed in the DPC when a
 * chunk completes.  v1 analysed the whole completed chunk on the assumption that the engine writes ahead of the
 * DMA by less than one chunk; in EXP2774 the timer-driven engine's lead was 31.7..36.7 ms (> 26.7 ms = one 1280-frame
 * chunk), so the start of the completed chunk was already rewritten for the next lap: false jumps and stale probes.
 * v2 judges only a window across the boundary the DMA has just crossed: the last AA_SPR_WINDOW frames of the
 * completed chunk and the first AA_SPR_WINDOW frames of the chunk being fetched now.  That window is the fetched
 * (or now-fetching) data of the current lap whenever AA_SPR_WINDOW < lead < 2 x chunk - AA_SPR_WINDOW.
 * The engine lead is measured directly: a rewrite boundary inside the completed chunk at offset o (the first jump
 * before the window) means the engine has pre-written lead = chunk + o frames.  No boundary: lead <= chunk.
 * Every window discontinuity is recorded with its offset from the chunk boundary (negative: in the completed chunk).
 * A jump is a step between consecutive samples of one channel larger than AA_SPR_JUMP (a quarter of full scale:
 * impossible for a sine below fs/6).  288 bytes.
 */
#define AA_SPR_VERSION 2u
#define AA_SPR_JUMP 0x40000000u
#define AA_SPR_FIRST_CHUNK 4u   /* the boundary whose first window frames are kept raw */
#define AA_SPR_WINDOW 256u      /* frames each side of the boundary (5.3 ms at 48 kHz) */
#define AA_SPR_EVENTS 8u
struct aa_spr_event {
    uint32_t completion;
    int32_t offset;            /* frames from the boundary: -WINDOW..-1 completed chunk, 0..WINDOW-1 next */
    uint32_t step;
    uint32_t channel;
};
struct aa_spk_pcm_rcpt {
    uint32_t version, chunks, last_completion, first_at;
    int32_t max[2], min[2];    /* window samples only */
    uint32_t or_words[2], and_words[2];
    uint32_t max_step[2], jumps[2];
    uint32_t first[16];        /* 8 frames x 2 words from the window start of boundary AA_SPR_FIRST_CHUNK */
    /* v2 */
    uint32_t window;           /* AA_SPR_WINDOW */
    uint32_t windows;          /* boundaries analysed with both sides present */
    uint32_t lead_seen;        /* completed chunks with a rewrite boundary (lead > chunk) */
    uint32_t lead_none;        /* completed chunks without one (lead <= chunk, or no detectable step) */
    uint32_t lead_min, lead_max, lead_last; /* frames; 0 = none seen */
    uint32_t events;           /* window discontinuities in all (the first AA_SPR_EVENTS kept) */
    struct aa_spr_event ev[AA_SPR_EVENTS];
};
struct aa_spr_state {
    int32_t prev[2];
    uint8_t prev_valid;        /* unused since v2 (each window is judged on its own) */
};
void AaSprReset(struct aa_spk_pcm_rcpt *r, struct aa_spr_state *s);
/* The boundary the DMA has just crossed: `done` = the completed chunk, `next` = the chunk it fetches now (NULL:
 * only the completed side), both `frames` x 2 interleaved 32-bit words; completion number `completion`. */
void AaSprBoundary(struct aa_spk_pcm_rcpt *r, struct aa_spr_state *s, const volatile uint32_t *done,
                   const volatile uint32_t *next, uint32_t frames, uint32_t completion);

/*
 * SpkDmaRcpt v1 (0.1.12.27, after EXP3308: the amplifiers repeat data that is not the tone): at every stream start,
 * for each 4 KiB page of the speaker ring, the physical address the DMA reaches beside the CPU's physical address of
 * the same byte.  The DMA side starts from the descriptor words really pushed and goes through the DART stream's own
 * TTBR register and the table entries as they stand in memory.  Reads only; needs no sound.
 * Its limits: the DART's cached translations cannot be read (a stale one is not seen), and both addresses are the
 * guest's (the hypervisor maps this RAM one to one).
 */
#define AA_SDR_VERSION 1u
#define AA_SDR_PAGES 8u
#define AA_SDR_CPU_PAGE 0x1000u
#define AA_SDR_BYTES 512u
struct aa_sdr_page {
    uint32_t ring_off;      /* of the page in the ring */
    uint32_t iova;          /* pushed descriptor + place in it */
    uint64_t l1e, l2e;      /* the DART table entries read */
    uint64_t dma_pa;        /* where they lead; 0: no valid walk */
    uint64_t cpu_pa;        /* the driver's mapping of the same byte */
    uint64_t mdl_pa;        /* the page handed to ACX (what the audio engine writes) */
};
struct aa_spk_dma_rcpt {
    uint32_t version, bytes, seq;
    uint32_t granted;       /* the DMA grant was held: the tables were read */
    uint64_t dart_pa;       /* the DART instance (its registers) */
    uint32_t dart_stream, dart_config, dart_enabled, dart_tcr, dart_ttbr0;
    uint32_t dart_error;    /* bit 31: a fault is recorded (any stream, any time since the last clear) */
    uint64_t l1_pa_dart;    /* the table TTBR names */
    uint64_t l1_pa_cpu, l2_pa_cpu; /* the driver's tables */
    uint32_t admac_ch, acx_packets, packet_bytes, chunk_bytes; /* chunk = one descriptor = one interrupt period */
    uint32_t ring_bytes, pages;
    uint32_t desc[2][4];    /* the last words pushed for ring descriptors 0 and 1 */
    struct aa_sdr_page page[AA_SDR_PAGES];
};
/*
 * SpkDartRcpt v1: the DART's fault register and the device address of the fault at three points of one speaker stream:
 * after its start, before its stop (the DMA still runs) and after it.  Written after the stop.  Reads only: a recorded
 * fault is never cleared, so one that was there at the start can hide a new one.
 */
#define AA_SDE_VERSION 1u
#define AA_SDE_BYTES 64u
enum aa_sde_point { AA_SDE_START = 0, AA_SDE_BEFORE_STOP = 1, AA_SDE_AFTER_STOP = 2, AA_SDE_POINTS = 3 };
struct aa_spk_dart_rcpt {
    uint32_t version, bytes;
    uint32_t seq;                      /* the stream start: seq of its SpkDmaRcpt */
    uint32_t dart_stream;              /* the speaker's stream id */
    uint32_t sample[AA_SDE_POINTS][3]; /* ERROR, ERROR_ADDR_LO, ERROR_ADDR_HI (0xffffffff: not read) */
    uint32_t points;                   /* bit per point taken */
    uint32_t running;                  /* 1: the stream still ran just before the stop; 0: it had stopped by itself */
    uint32_t rsvd;
};
/*
 * SpkDartTestRcpt v1, S-RING test build only (/p:AaSpkDartTest=true): what the two switches did at the last mapping of
 * the speaker ring, and TCR and TTBR of all 16 streams as they stood just before it.  Registers are read only.
 */
#ifdef AA_SPK_DART_TEST
#if !defined(AA_SPK_STAGE_SILENT)
#error "AA_SPK_DART_TEST: needs the silent stage"
#endif
#if defined(AA_SPK_GUARD_TEST)
#error "AA_SPK_DART_TEST: one test at a time"
#endif
#endif
#define AA_SDT_VERSION 1u
#define AA_SDT_BYTES 352u
#define AA_SDT_NOT_RUN 0xffffffffu
struct aa_spk_dart_test_rcpt {
    uint32_t version, bytes;
    uint32_t seq;          /* mappings of the speaker ring since the device started */
    uint32_t place;        /* SpeakerDartPlace: enum aa_spk_place; 0xffffffff: not readable, no stream */
    uint32_t flush_all;    /* SpeakerDartFlushAll: 1 = every stream's cached translations dropped after the mapping */
    uint32_t map_status;   /* NTSTATUS of the mapping */
    uint32_t flush_status; /* NTSTATUS of the full invalidate; AA_SDT_NOT_RUN */
    uint32_t enabled;      /* ENABLED_STREAMS */
    uint32_t tcr[16];
    uint32_t ttbr[16][4];
};
/* The 4 KiB pages listed for a ring: all of them, or the first seven and the last. */
uint32_t AaSdrPageCount(uint32_t ring_bytes);
uint32_t AaSdrPageOffset(uint32_t ring_bytes, uint32_t i);
/* Fills iova, l1e, l2e and dma_pa.  -1 (dma_pa 0) when TTBR does not name the table at l1_pa, the L1 entry does not
 * name the one at l2_pa, or an entry is not valid. */
int AaDartWalk(uint32_t ttbr, const volatile uint64_t *l1, uint64_t l1_pa, const volatile uint64_t *l2, uint64_t l2_pa,
               uint32_t iova, struct aa_sdr_page *p);

#ifdef __cplusplus
}
#endif
