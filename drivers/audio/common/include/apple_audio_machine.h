/*
 * Apple-silicon audio: machine and SoC descriptions.
 *
 * Driver logic never names a machine or a SoC.  Everything that differs
 * between machines (MMIO, interrupts, MCA routing, NCO wiring, ADMAC channel
 * numbers, codec and amplifier parts, speaker count, protection parameters)
 * lives in one `struct aa_machine`, generated from config/<machine>-audio.json
 * by tools/generate_audio_contract.py into apple_audio_machines.generated.c.
 * A port to another Mac adds a JSON file (and, for a new codec or amplifier
 * part, one backend in apple_audio_codecs.c).  DESIGN.md "Portability".
 */
#pragma once

#include "apple_audio_hw.h"
#include "apple_audio_amp.h"
#include "apple_audio_codecs.h" /* enum aa_codec_kind / aa_amp_kind: the part backends */
#include "speaker_protection.h"

#ifdef __cplusplus
extern "C" {
#endif

/* MMIO roles: the six required ranges, then the optional ones (present in _CRS only with the
 * matching ACPI variant, and in the machine table only when the contract has the role; absent =
 * {0, 0}).  The driver identifies each _CRS memory range by its exact base and size
 * (AaMachineMemAccept), so the _CRS order is not part of the contract. */
enum aa_mmio_role {
    AA_MMIO_MCA_CLUSTER = 0,
    AA_MMIO_MCA_SWITCH = 1,
    AA_MMIO_ADMAC = 2,
    AA_MMIO_NCO = 3,
    AA_MMIO_CODEC_I2C = 4,
    AA_MMIO_DART = 5,
    AA_MMIO_COUNT = 6,   /* required ranges */
    AA_MMIO_AMP_I2C = 6,   /* optional: speaker amp I2C bus (P1) */
    AA_MMIO_SDZ_GUARD = 7, /* optional: m1n1 SDZ guard page, one 4 KiB EL2 page (P2) */
    AA_MMIO_MAX = 8
};

/* Interrupt roles in the order of the ACPI _CRS interrupt resources. */
enum aa_irq_role {
    AA_IRQ_ROLE_ADMAC = 0,
    AA_IRQ_ROLE_CODEC_I2C = 1,
    AA_IRQ_ROLE_COUNT = 2
};

enum aa_dart_type {
    AA_DART_NONE = 0,
    AA_DART_GEN1 = 1 /* first-generation DART layout (m1n1 dart.c first-generation parameters) */
};

struct aa_mmio_desc {
    uint64_t base;
    uint64_t size;
};

struct aa_soc_desc {
    const char *name;
    uint64_t nco_ref_hz;
    uint32_t i2c_ref_hz;
    uint8_t mca_nclusters;
    uint8_t nco_for_cluster[8];
    uint8_t admac_nchannels;
    uint8_t admac_irq_index;
    enum aa_dart_type dart_type;
};

struct aa_dma_desc {
    uint8_t dart_stream;
    uint64_t iova_base;
    uint64_t ram_identity_base; /* guest RAM range where IPA == PA */
    uint64_t ram_identity_end;
    uint64_t alias_pa;          /* PA range backing the low IPA window: never a DMA target */
    uint64_t alias_size;
};

struct aa_link_desc {
    uint8_t present;
    uint8_t fe_cluster;
    uint8_t be_port_mask;       /* backend ports driven by this link */
    uint8_t admac_tx_channel;
    uint8_t admac_rx_channel;
    uint8_t slots;
    uint8_t slot_width;
    uint16_t bclk_ratio;
    uint32_t max_bclk_hz;
};

struct aa_codec_desc {
    enum aa_codec_kind kind;
    uint8_t i2c_addr;
    uint32_t i2c_bus_hz;
    uint32_t jack_poll_ms;
    uint8_t ts_inv;          /* DT cirrus,ts-inv */
    uint32_t hsbias_ramp_ms;   /* headset bias settling before auto-detect (see config source note) */
    uint32_t hsdet_timeout_ms; /* bound on the polled auto-detect */
    int32_t hp_max_db;         /* headphone mixer ceiling (dB, <= 0): no driver path exceeds it */
};

/* Headphone mixer target: user level (centi-dB, rounded toward attenuation)
 * clamped to the machine ceiling; never above 0 dB. */
int32_t AaHpTargetDb(int32_t user_cdb, int32_t ceiling_db);

#define AA_MAX_AMPS 2u

/* Per-amplifier TDM wiring of the speaker link (machine table: speakers.amps[]). */
struct aa_amp_link {
    uint8_t rx_slot;      /* playback slot (the amp's TDM RX slot register) */
    uint8_t vsense_slot;  /* V sense TX slot (8-bit units) */
    uint8_t isense_slot;  /* I sense TX slot */
    uint8_t i2c_role;     /* aa_mmio_role of the amp's I2C controller; AA_MMIO_MAX = not in this contract */
    uint8_t i2c_addr;     /* 7-bit device address on that controller */
    uint32_t i2c_bus_hz;  /* that controller's bus speed (machine table; the codec's when shared) */
};

struct aa_amp_desc {
    enum aa_amp_kind kind;
    uint8_t count;
    uint8_t amp_gain_cap_step;
    struct aa_amp_link link[AA_MAX_AMPS];
};

struct aa_machine {
    const char *machine_id;   /* ACPI AMID string (the machine model id) */
    const char *acpi_hid;
    uint32_t contract_version;
    const struct aa_soc_desc *soc;
    struct aa_mmio_desc mmio[AA_MMIO_MAX];
    uint32_t guest_vintid[AA_IRQ_ROLE_COUNT];
    struct aa_link_desc headphone;
    struct aa_codec_desc hp_codec;
    struct aa_link_desc speakers;
    struct aa_amp_desc amps;
    const struct sp_model_params *protection; /* NULL: speakers never enabled */
    uint8_t speakers_enabled;
    uint32_t dma_window_bytes;
    struct aa_dma_desc dma;
    /* Speaker V/I sense capture (stage 1, diagnostic): its own FE cluster as a clock consumer of the
     * speaker ports (be_port_mask), RXB -> admac_rx_channel (4 x cluster + 3), 16 x 16-bit slots. */
    struct aa_link_desc sense;
};

/* Generated table. */
extern const struct aa_machine *const g_aa_machines[];
extern const uint32_t g_aa_machine_count;

/* The bus speed of an I2C controller role (enum aa_mmio_role): the codec's for AA_MMIO_CODEC_I2C, the
 * speed of the amp link on that controller for an amp-only role; 0 for any other role. */
uint32_t AaMachineI2cHz(const struct aa_machine *m, uint32_t role);

/* Lookup by ACPI AMID string; NULL (fail closed) for unknown machines. */
const struct aa_machine *AaMachineFind(const char *machine_id, size_t len);

/* One _CRS memory descriptor against the machine table: returns the role (enum aa_mmio_role)
 * whose exact base and size it carries, or -1 when no role matches (wrong base/size, or an
 * optional role this machine does not have) or that role is already in seen_mask (bit per role:
 * a duplicate).  Any _CRS order. */
int AaMachineMemAccept(const struct aa_machine *m, uint32_t seen_mask, uint64_t base, uint64_t length);
/* The set of accepted roles: every required role, plus any subset of the machine's optional ones. */
int AaMachineMemSetOk(const struct aa_machine *m, uint32_t seen_mask);

/*
 * Headphone link for a rate.  Fills the speaker ports of the same machine
 * into forbidden_port_mask, so every TX plan built from it refuses them.
 */
int AaMachineHeadphoneLink(const struct aa_machine *m, uint32_t sample_rate,
                           struct aa_link_config *out);

/* ------------------------------------------------------------------------
 * Part backends.  One table per codec / amplifier family; machines select
 * them by kind.
 * ------------------------------------------------------------------------ */
struct aa_hp_codec_ops {
    uint32_t chip_id;
    uint8_t paged;               /* 16-bit regs: page byte to page_select_reg first */
    uint8_t page_select_reg;
    uint16_t devid_regs[3];
    uint16_t mixer_regs[2];
    uint16_t jack_status_reg;
    uint8_t jack_inserted_mask;
    uint32_t (*device_id)(uint8_t a, uint8_t b, uint8_t c);
    int (*plan_init)(struct aa_plan *plan);
    int (*plan_configure)(uint32_t sclk_hz, uint32_t rate, uint32_t channels,
                          uint32_t sample_bytes, struct aa_plan *plan);
    int (*plan_unmute)(uint32_t sclk_hz, uint32_t rate, struct aa_plan *plan);
    int (*plan_mute)(struct aa_plan *plan);
    uint32_t (*mixer_reg)(int32_t gain_db);
    int (*plan_jack_init)(int ts_inv, struct aa_plan *plan);
    int (*jack_state)(uint8_t status); /* 1 plugged, 0 unplugged, -1 transition */
    /* Headset microphone (capture over the same link; clocks owned by the link). */
    uint16_t hs_det_status_reg;
    int (*plan_hs_detect_start)(uint32_t ramp_us, uint32_t timeout_us, struct aa_plan *plan);
    int (*plan_hs_detect_finish)(struct aa_plan *plan);
    int (*plan_hs_bias_off)(struct aa_plan *plan);
    int (*hs_has_mic)(uint8_t hs_det_status);  /* 1: headset with a microphone */
    int (*plan_hp_mute)(int mute, struct aa_plan *plan); /* output mute only, clocks untouched */
    int (*plan_capture_format)(uint32_t sample_bytes, struct aa_plan *plan);
    int (*plan_capture_power_up)(struct aa_plan *plan);
    int (*plan_capture_power_down)(struct aa_plan *plan);
    /* Mixer level ramp from_db -> to_db (both <= 0) in step_db steps, step_us apart. */
    int (*plan_mixer_ramp)(int32_t from_db, int32_t to_db, uint32_t step_db, uint32_t step_us,
                           struct aa_plan *plan);
};

/* struct aa_amp_ops: apple_audio_amp.h.  Both tables live in apple_audio_codecs.c. */
const struct aa_hp_codec_ops *AaHpCodecOps(enum aa_codec_kind kind);
const struct aa_amp_ops *AaAmpOps(enum aa_amp_kind kind);

#ifdef __cplusplus
}
#endif
